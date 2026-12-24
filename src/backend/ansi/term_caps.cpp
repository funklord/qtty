// src/backend/ansi/term_caps.cpp -- the reply parser. See term_caps.h for why
// it is separate from the I/O that collects the bytes.
#include "term_caps.h"
#include "shared_pixels.h"

#include <poll.h>
#include <unistd.h>

#include <QElapsedTimer>

namespace Qtty {
namespace {

// A decimal run at *i, advancing it. Returns -1 when there are no digits at
// all, which is what separates "parameter absent" from "parameter zero" -- a
// distinction every one of the reports below depends on.
int scan_uint(const QByteArray &b, int &i) {
	long v = 0;
	int digits = 0;
	while (i < b.size() && b[i] >= '0' && b[i] <= '9') {
		if (v < 1000000) v = v * 10 + (b[i] - '0');
		++i;
		++digits;
	}
	return digits ? int(v) : -1;
}

int hex_digit(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

// The kitty graphics reply, ESC _ G <key=value pairs> ; <status> ESC \.
//
// A terminal implementing the protocol answers OK to a query action; one that
// implements it but refused this particular image answers an error code. Both
// prove the protocol is there, which is the question being asked -- and only
// OK is accepted anyway, because a terminal that cannot take a single 1x1
// direct-transmission pixel is not one to send an image to.
// An OK to the kitty query with image id `id`. BY ID, now that two queries
// are asked -- 31 plain and 32 compressed -- and the answer to one says
// nothing about the other. The id is a whole key in the control data, so
// i=31 does not match i=310. `also`, when given, is a second key the reply
// must carry: the frame edit's answer is `i=34,r=1;OK`.
bool find_kitty(const QByteArray &b, int id, const char *also = nullptr) {
	const QByteArray key = "i=" + QByteArray::number(id);
	for (int i = 0; i + 3 < b.size(); ++i) {
		if (uchar(b[i]) != 0x1b || b[i + 1] != '_' || b[i + 2] != 'G') continue;
		int j = i + 3;
		while (j < b.size() && b[j] != ';' && uchar(b[j]) != 0x1b) ++j;
		if (!(j + 2 < b.size() && b[j] == ';' && b[j + 1] == 'O' && b[j + 2] == 'K'))
			continue;
		const QList<QByteArray> items = b.mid(i + 3, j - i - 3).split(',');
		if (items.contains(key) && (!also || items.contains(also)))
			return true;
	}
	return false;
}

// Device attributes, ESC [ ? <p> ; <p> ; ... c. Attribute 4 means sixel, and
// has since the VT240.
//
// Parsed as a parameter LIST rather than searched for the text "4", which
// would match the 4 inside 14 -- the DEC national-replacement-character-sets
// attribute -- and report sixel on a terminal that has none.
void scan_da(const QByteArray &b, TermCaps &out) {
	for (int i = 0; i + 2 < b.size(); ++i) {
		if (uchar(b[i]) != 0x1b || b[i + 1] != '[') continue;
		int j = i + 2;
		if (b[j] == '?' || b[j] == '>') ++j;
		bool saw_param = false, sixel = false;
		for (;;) {
			const int v = scan_uint(b, j);
			if (v >= 0) {
				saw_param = true;
				if (v == 4) sixel = true;
			}
			if (j < b.size() && b[j] == ';') { ++j; continue; }
			break;
		}
		if (!saw_param || j >= b.size() || b[j] != 'c') continue;
		out.answered = true;
		if (sixel) out.sixel = true;
		return;
	}
}

// The window-operation reports, ESC [ <what> ; height ; width t.
//   4  the text area in pixels
//   6  one cell in pixels
//
// Height first. xterm's window operations report rows before columns
// throughout, and swapping them stretches every image by the cell aspect --
// a wrong picture rather than a missing one, which is the worse failure.
void scan_winop(const QByteArray &b, TermCaps &out) {
	for (int i = 0; i + 2 < b.size(); ++i) {
		if (uchar(b[i]) != 0x1b || b[i + 1] != '[') continue;
		int j = i + 2;
		const int what = scan_uint(b, j);
		if (what != 4 && what != 6) continue;
		if (j >= b.size() || b[j] != ';') continue;
		++j;
		const int h = scan_uint(b, j);
		if (h < 0 || j >= b.size() || b[j] != ';') continue;
		++j;
		const int w = scan_uint(b, j);
		if (w < 0 || j >= b.size() || b[j] != 't') continue;
		if (w > 0 && h > 0) {
			// A CELL NO TERMINAL COULD HAVE IS REFUSED. scan_uint() stops
			// accumulating at a million, so the value cannot overflow an
			// int on its own -- and AnsiBackend::for_terminal() multiplies
			// it by an image's width before dividing, which is a product
			// nothing bounded. Measured: 9999999 by a 215-pixel image is
			// already past INT_MAX, and an ordinary 80-column frame at a
			// 10-pixel cell is 800 px wide, so the overflow is reachable
			// by every picture rather than by a large one. Signed overflow
			// is undefined and what survives it becomes a QImage size.
			//
			// 8192 because nothing on a screen is wider than the screen
			// and the widest display that exists is 8K at 7680 px. A cell
			// at that bound times an image the size of the same screen is
			// 6.3e7, which is two orders inside an int.
			//
			// REFUSED rather than clamped -- the resize report's answer
			// rather than the mouse coordinate's, and for the reason that
			// separates those two: a cell report carries nothing but
			// geometry, so there is no transition to preserve. Refusing it
			// leaves cell_px invalid, which is exactly the state of a
			// terminal that never answered CSI 16t at all, and
			// for_terminal() already sends the image unscaled in that
			// state. A clamped cell would scale every picture by a number
			// the terminal never said.
			//
			// The bound is the CELL's alone. text_px has one consumer in
			// the tree -- qtty-negotiate, printing whether it was
			// answered -- and no arithmetic anywhere, so a bound on it
			// would refuse a report nothing reads.
			if (what == 6) {
				if (w <= kMaxCellPx && h <= kMaxCellPx)
					out.cell_px = QSize(w, h);
			} else {
				out.text_px = QSize(w, h);
			}
		}
	}
}

// XTGETTCAP, ESC P 1 + r <hex name> [= <hex value>] [; ...] ST. A leading 1
// is the success form; 0 means the terminal knows the request and has none of
// the capabilities asked for.
//
// "RGB" and "Tc" are the two spellings terminfo uses for direct colour. Asked
// rather than taken from $COLORTERM, which is inherited by everything the
// shell starts and so survives an ssh to a machine whose terminal is not the
// one that set it.
//
// "rep" is ECMA-48 REP, asked in a request of its own: in xterm "an invalid
// name ... ends processing of the list of names" (ctlseqs), so asking for it
// beside RGB would cost direct colour on a terminal that has that and not
// rep -- xterm itself, whose table holds key names, Co, TN and RGB, answers
// rep with 0 and so gets no REP, though it has it. Every reply is read, the
// two requests being answered separately.
void scan_tcap(const QByteArray &b, TermCaps &out) {
	static const QByteArray rgb_hex("524742");     // "RGB"
	static const QByteArray tc_hex("5463");        // "Tc"
	static const QByteArray rep_hex("726570");     // "rep"
	for (int i = 0; i + 4 < b.size(); ++i) {
		if (uchar(b[i]) != 0x1b || b[i + 1] != 'P') continue;
		int j = i + 2;
		if (j + 2 >= b.size() || b[j] != '1' || b[j + 1] != '+' || b[j + 2] != 'r')
			continue;
		j += 3;
		while (j < b.size() && uchar(b[j]) != 0x1b && uchar(b[j]) != 0x07) {
			const int name = j;
			while (j < b.size() && b[j] != '=' && b[j] != ';'
			       && uchar(b[j]) != 0x1b && uchar(b[j]) != 0x07)
				++j;
			const QByteArray got = b.mid(name, j - name);
			if (got == rgb_hex || got == tc_hex) out.truecolor = true;
			if (got == rep_hex) out.rep = true;
			while (j < b.size() && b[j] != ';'
			       && uchar(b[j]) != 0x1b && uchar(b[j]) != 0x07)
				++j;
			if (j < b.size() && b[j] == ';') ++j;
		}
		i = j;
	}
}

// The OSC 11 and OSC 10 replies -- the background and the foreground --
// ESC ] 1N ; rgb:<r>/<g>/<b> ST. One function because the two differ in
// exactly one digit, and a second copy of this loop would be a second thing
// to be wrong about digit scaling.
//
// Each component is one to four hex digits and is scaled to eight bits by ITS
// OWN width: "rgb:f/f/f" is white, and reading the first two digits of each
// field would make it near-black on every terminal that answers in the short
// form.
//
// `known` and `rgb_out` are passed rather than the whole TermCaps so that the
// caller names which colour it is asking for. The two answers are separate
// facts and must stay separate: a terminal that reports its background and
// not its foreground has said nothing about whether it is dark, and merging
// them into one "colours known" flag would turn that silence into an answer.
void scan_osc_color(const QByteArray &b, const QByteArray &prefix,
                    bool &known, unsigned char *rgb_out) {
	for (int i = 0; i + prefix.size() < b.size(); ++i) {
		if (b.mid(i, prefix.size()) != prefix) continue;
		int j = i + prefix.size();
		unsigned char rgb[3];
		int width[3] = {0, 0, 0};
		// A prefix that does not parse abandons THIS candidate and not the
		// search. These were returns, which gave up on the whole buffer --
		// so one truncated reply, or the literal text of one arriving as
		// type-ahead, hid every later reply behind it. Measured: a good
		// reply after a truncated one was not read, and bg_known is what
		// decides whether the terminal is dark.
		//
		// scan_osc4 below already looks on, which is what said this was a
		// slip rather than a rule.
		bool ok = true;
		for (int c = 0; c < 3 && ok; ++c) {
			long v = 0;
			int digits = 0;
			while (j < b.size() && hex_digit(b[j]) >= 0 && digits < 4) {
				v = v * 16 + hex_digit(b[j]);
				++j;
				++digits;
			}
			if (digits == 0) { ok = false; break; }
			const long span = (1L << (4 * digits)) - 1;
			rgb[c] = (unsigned char)((v * 255 + span / 2) / span);
			width[c] = digits;
			if (c < 2) {
				if (j >= b.size() || b[j] != '/') { ok = false; break; }
				++j;
			}
		}
		if (!ok) continue;
		// EQUAL WIDTHS, which is what tells a torn reply from a short one.
		// project.md 8.733.
		//
		// parse_string_sequence() hands this function a body with NO
		// terminator in two situations, and from here they look alike: an ST
		// split across two reads, where the body is complete and must be
		// read, and `if (c == 0x1b) return i;` abandoning a sequence torn in
		// the middle of a channel, where it must not. Requiring a terminator
		// was the first attempt and the suite refused it, because the
		// split-ST case is deliberate and has a check of its own.
		//
		// X11's own rgb: form settles it. Each channel carries one to four
		// hex digits and they are the SAME width -- XParseColor reads them
		// that way -- so a reply whose last channel is narrower than the
		// first was cut rather than sent. Measured: `rgb:1c1c/1c1c/1`
		// parses cleanly and commits blue 17 where the whole reply says 28,
		// and that value is what this library contrasts everything against.
		// ONLY WHERE THE BODY IS UNTERMINATED, which is the whole of
		// where the ambiguity lives. X11's rgb: form allows one to four
		// hex digits per channel INDEPENDENTLY -- `rgb:f/ff/fff` is legal
		// and each field is scaled by its own width, which this function
		// has always done -- so a width rule applied to a TERMINATED reply
		// would refuse something a terminal is entitled to send. None was
		// found on this machine, every rgb: literal under /usr/share being
		// equal-width, but absence here is not a licence to narrow the
		// wire format.
		//
		// Unterminated is different: there the body is either a split ST,
		// complete, or a tear, short. A tear can only shorten the LAST
		// channel, since it is a suffix cut -- so equal widths means not
		// torn, and that is the one place the rule is both needed and
		// sound.
		const bool terminated =
		    j < b.size()
		    && (b[j] == 0x07
		        || (b[j] == 0x1b && j + 1 < b.size() && b[j + 1] == '\\'));
		if (!terminated
		    && !(width[0] == width[1] && width[1] == width[2]))
			continue;
		known = true;
		rgb_out[0] = rgb[0]; rgb_out[1] = rgb[1]; rgb_out[2] = rgb[2];
		return;
	}
}

// The OSC 4 reply, ESC ] 4 ; <index> ; rgb:RRRR/GGGG/BBBB ST -- one reply per
// index, so a query naming several gets several back.
//
// The components are scaled by their own digit width exactly as OSC 11's are,
// and for the same reason: "rgb:f/f/f" is white and reading two digits per
// field would make it near-black.
void scan_osc4(const QByteArray &b, TermCaps &out) {
	static const QByteArray prefix("\033]4;");
	for (int i = 0; i + prefix.size() < b.size(); ++i) {
		if (b.mid(i, prefix.size()) != prefix) continue;
		int j = i + prefix.size();
		const int index = scan_uint(b, j);
		if (index < 0 || index > 15) continue;      // only the low sixteen asked
		if (j + 5 >= b.size() || b.mid(j, 5) != QByteArrayLiteral(";rgb:")) continue;
		j += 5;
		unsigned char rgb[3];
		bool ok = true;
		for (int c = 0; c < 3 && ok; ++c) {
			long v = 0;
			int digits = 0;
			while (j < b.size() && hex_digit(b[j]) >= 0 && digits < 4) {
				v = v * 16 + hex_digit(b[j]);
				++j;
				++digits;
			}
			if (digits == 0) { ok = false; break; }
			const long span = (1L << (4 * digits)) - 1;
			rgb[c] = (unsigned char)((v * 255 + span / 2) / span);
			if (c < 2) {
				if (j >= b.size() || b[j] != '/') { ok = false; break; }
				++j;
			}
		}
		if (!ok) continue;
		if (out.palette16.isEmpty()) out.palette16.resize(16);
		out.palette16[index] = qRgb(rgb[0], rgb[1], rgb[2]);
	}
}

// The DECRPM reply, ESC [ ? <mode> ; <value> $ y.
//
// The "$" is an INTERMEDIATE byte rather than a final, which is what made this
// reply wedge the CSI parser before intermediates were handled: it waited for
// a final it would never see, and every key behind it was stuck.
void scan_decrqm(const QByteArray &b, TermCaps &out) {
	for (int i = 0; i + 4 < b.size(); ++i) {
		if (uchar(b[i]) != 0x1b || b[i + 1] != '[' || b[i + 2] != '?') continue;
		int j = i + 3;
		const int mode = scan_uint(b, j);
		if (mode < 0 || j >= b.size() || b[j] != ';') continue;
		++j;
		const int value = scan_uint(b, j);
		if (value < 0 || j + 1 >= b.size()) continue;
		if (b[j] != '$' || b[j + 1] != 'y') continue;
		out.dec_modes.insert(mode, value);
	}
}

} // namespace

int dec_mode(const TermCaps &caps, int mode) {
	return caps.dec_modes.value(mode, -1);
}

bool mode_usable(const TermCaps &caps, int mode, bool assumed) {
	const int v = dec_mode(caps, mode);
	if (v < 0) return assumed;                    // silence: learned nothing
	// 4 is DECRPM's "permanently reset": the terminal saying it will never
	// honour the mode. Treating every non-zero value as usable made that a
	// yes, and for DEC 2026 the answer decides what goes on the wire -- a
	// set/reset pair around every frame, in a mode the terminal has refused.
	// 3, "permanently set", stays usable: it is on and cannot be turned off,
	// which is the mode working.
	return v != 0 && v != 4;                                // 0 is the only definite no
}


// The environment says tmux and the terminal answered with another name. Set
// by ask_name(), below.
static bool s_not_tmux = false;

bool inside_tmux() {
	if (s_not_tmux) return false;
	if (!qgetenv("TMUX").isEmpty()) return true;
	// $TERM alone is weaker and is used only to say yes, never to rule tmux
	// out: a terminal calling itself screen or tmux is one, and being wrong
	// costs a wrapper that the terminal ignores as an unknown DCS string.
	const QByteArray term = qgetenv("TERM").toLower();
	return term.startsWith("screen") || term.startsWith("tmux");
}

QByteArray tmux_wrap(const QByteArray &payload) {
	QByteArray out("\033Ptmux;");
	for (char c : payload) {
		out += c;
		if (uchar(c) == 0x1b) out += c;       // every ESC is doubled
	}
	out += "\033\\";
	return out;
}

// The ground pair, in the order the replies come back. Named rather than left
// inline in caps_query() because a handover asks exactly this again, and the
// alternative is the same query spelled in two places -- see the header, and
// queried_modes() below, which exists because that already happened once.
QByteArray ground_query() {
	return QByteArray(
	    // Background, which every tier below kitty needs: they composite an
	    // image's alpha against it themselves.
	    "\033]11;?\033\\"
	    // And the foreground, which is asked for ONE reason: the background
	    // alone cannot say whether the terminal is dark. That answer is the
	    // comparison between a background and its OWN foreground -- a pair a
	    // legible scheme keeps well apart -- and a background weighed
	    // against a fixed midpoint instead has no such floor between its
	    // operands, so a mid-grey terminal is decided by the constant rather
	    // than by the terminal. One more OSC in a query already carrying
	    // four, ignored by anything that does not implement it exactly as
	    // OSC 11 is.
	    "\033]10;?\033\\");
}

// The low sixteen palette entries. Only these: 16 to 255 are a formula every
// terminal shares, so asking would be 240 round trips to learn what is
// already known. Several index/? pairs in one OSC, answered one reply each.
QByteArray palette_query() {
	return QByteArray(
	    "\033]4;0;?;1;?;2;?;3;?;4;?;5;?;6;?;7;?"
	    ";8;?;9;?;10;?;11;?;12;?;13;?;14;?;15;?\033\\");
}

// The text area and one cell, both in pixels. The cell is what keeps an
// image's aspect ratio: a half-block pixel is one cell wide and half a cell
// tall, and treating that as square squashes every picture on a terminal
// whose cells are not 1:2. Named for the same reason as ground_query(): a
// resize asks it again.
QByteArray size_query() {
	return QByteArrayLiteral("\033[14t\033[16t");
}

QByteArray shared_query(const QByteArray &name) {
	return "\033_Gi=35,s=1,v=1,a=q,t=s,f=24,S=3;" + name.toBase64() + "\033\\";
}

QByteArray caps_query(bool tmux_answers) {
	// In the order the replies are expected back, with primary device
	// attributes LAST as the fence.
	return QByteArray(
	    // The kitty protocol's own "can you hear me": a query action carrying
	    // one 24-bit pixel of direct data. A terminal without the protocol
	    // ignores the APC string entirely, which is what makes it safe to
	    // send blind to something that may be anything at all.
	    "\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\033\\"
	    // The same pixel zlib-compressed, which only a terminal that will
	    // inflate a transmit answers OK (TermCaps::kitty_zlib). The payload
	    // is zlib.compress(b"\0\0\0"), base64.
	    "\033_Gi=32,s=1,v=1,a=q,t=d,f=24,o=z;eJxjYGAAAAADAAE=\033\\"
	    // And the control: the same query with a payload that is not zlib
	    // at all (three zero bytes), which a terminal that really inflates
	    // must refuse. Kitty answers it EINVAL, "Failed to inflate image
	    // data"; BeerSSH before its 0be6034 answered every query OK, drew
	    // no compressed picture, and so got a blank screen in place of
	    // every frame. An OK here makes the OK to i=32 worthless.
	    "\033_Gi=33,s=1,v=1,a=q,t=d,f=24,o=z;AAAA\033\\"
	    // The frame edit (TermCaps::kitty_frames): store one pixel as i=34,
	    // its own answer silenced (q=1 keeps errors), edit it in place, and
	    // free it. Kitty answers the edit `i=34,r=1;OK`, and an edit of an
	    // image it does not hold ENOENT -- measured 2026-12-15.
	    "\033_Gi=34,s=1,v=1,a=t,t=d,f=24,q=1;AAAA\033\\"
	    "\033_Gi=34,r=1,s=1,v=1,a=f,t=d,f=24,X=1;AAAA\033\\"
	    "\033_Ga=d,d=I,i=34,q=2\033\\"
	    // Direct colour, asked rather than inherited.
	    "\033P+q524742;5463\033\\"
	    // Whether the terminal repeats a character on CSI n b, alone.
	    "\033P+q726570\033\\"
	    // The ground pair and the sizes, from their own functions for the
	    // same reason; left out where tmux answers them, at collect_caps().
	    + (tmux_answers ? ground_query() + size_query() : QByteArray()) +
	    // What the terminal makes of the modes qtty has just switched on.
	    // Asked rather than assumed: qtty reported mouse and bracketed paste
	    // from whether it got RAW MODE, which is a fact about the local tty
	    // and says nothing whatever about what the terminal understands.
	    "\033[?1006$p"                            // SGR mouse
	    "\033[?1004$p"                            // focus reporting
	    "\033[?2004$p"                            // bracketed paste
	    "\033[?2026$p"                            // synchronised output
	    // The low sixteen palette entries, from palette_query() so the
	    // handover re-ask and this batch cannot disagree about what was
	    // asked for.
	    + palette_query() +
	    // The kitty keyboard protocol: "what are your current flags". A
	    // terminal that implements it answers CSI ? <flags> u, and one that
	    // does not ignores an unknown CSI as it ignores any other -- which
	    // is what makes this safe to send blind, the same argument the
	    // kitty graphics query above rests on.
	    //
	    // It is asked because a terminal cannot otherwise SAY Ctrl+Shift+C.
	    // A control byte carries no shift bit, so every Ctrl+Shift+letter
	    // arrives as the plain control chord and an application binding one
	    // is binding something no terminal can send.
	    "\033[?u"
	    // And xterm's modifyOtherKeys, XTQMODKEYS: the keyboard's next step
	    // down where the kitty protocol is not there. Asked, not assumed,
	    // because setting it is CSI > 4 ; 2 m, which a parser that does not
	    // know the '>' could take for an SGR.
	    "\033[?4m"
	    // The media APC (project.md 8.816): does the terminal play sound,
	    // and where to send it. An APC like the kitty query, ignored by a
	    // terminal that does not know it, for the same reason.
	    "\033_media;a=q\033\\"
	    // And kitty's notifications, OSC 99: which of them it shows. A
	    // string sequence again, so what does not know it drops it whole.
	    "\033]99;i=qtty-query:p=?;\033\\"
	    // Device attributes, doubling as the sixel probe and as the fence.
	    "\033[c");
}

QVector<int> queried_modes() {
	QVector<int> modes;
	const QByteArray q = caps_query();
	int i = 0;
	while ((i = q.indexOf("\033[?", i)) >= 0) {
		i += 3;
		int j = i;
		while (j < q.size() && q[j] >= '0' && q[j] <= '9') ++j;
		if (j < q.size() - 1 && q[j] == '$' && q[j + 1] == 'p')
			modes.append(q.mid(i, j - i).toInt());
		i = j;
	}
	return modes;
}

// The kitty keyboard protocol's reply, CSI ? <flags> u. Only its PRESENCE is
// read: the flags say what the terminal is doing now, and qtty is about to
// push its own.
//
// Anchored on the whole shape rather than on "?" and "u" separately, because
// a reply is not the only thing in the buffer -- a DECRPM answer is
// CSI ? 1006 ; 1 $ y and shares the prefix, and type-ahead can put anything
// between them.
static void scan_kbd(const QByteArray &buf, TermCaps &out) {
	int i = 0;
	while ((i = buf.indexOf("\033[?", i)) >= 0) {
		int j = i + 3;
		while (j < buf.size() && buf[j] >= '0' && buf[j] <= '9') ++j;
		if (j > i + 3 && j < buf.size() && buf[j] == 'u') {
			out.kbd_protocol = true;
			return;
		}
		i += 3;
	}
}

// xterm's answer to XTQMODKEYS, CSI > 4 ; <value> m. Anchored on the whole
// shape for scan_kbd()'s reason: an SGR in type-ahead is CSI ... m too.
static void scan_modkeys(const QByteArray &buf, TermCaps &out) {
	int i = 0;
	while ((i = buf.indexOf("\033[>4;", i)) >= 0) {
		int j = i + 5;                            // past ESC [ > 4 ;
		while (j < buf.size() && buf[j] >= '0' && buf[j] <= '9') ++j;
		if (j > i + 5 && j < buf.size() && buf[j] == 'm') {
			out.modify_other_keys = true;
			return;
		}
		i += 5;
	}
}

// ESC _ media;a=q;v=1,pcm=s16le,rates=8000-192000,ch=1:2[,socket=tcp:
// 127.0.0.1:PORT,token=HEX] ESC \ -- BeerSSH's, the one there is. A
// socket that is not loopback TCP is not taken: the program would be
// sending sound, with the terminal's token, to another machine.
static void scan_media(const QByteArray &b, TermCaps &out) {
	const QByteArray head = QByteArrayLiteral("\033_media;a=q;");
	const int at = b.indexOf(head);
	if (at < 0) return;
	const int from = at + head.size();
	int end = b.indexOf('\033', from);
	if (end < 0) return;
	const QList<QByteArray> items = b.mid(from, end - from).split(',');
	TermCaps got = out;
	got.media_pcm.clear();
	got.media_rate_lo = got.media_rate_hi = 0;
	got.media_ch_lo = got.media_ch_hi = 0;
	got.media_port = 0;
	got.media_token.clear();
	const auto range = [](const QByteArray &v, char sep, int &lo, int &hi) {
		const int s = v.indexOf(sep);
		bool a = false, c = false;
		lo = (s < 0 ? v : v.left(s)).toInt(&a);
		hi = (s < 0 ? v : v.mid(s + 1)).toInt(&c);
		if (!a || !c || lo <= 0 || hi < lo) lo = hi = 0;
	};
	for (const QByteArray &item : items) {
		const int eq = item.indexOf('=');
		if (eq <= 0) continue;
		const QByteArray k = item.left(eq), v = item.mid(eq + 1);
		if (k == "pcm" && v == "s16le") got.media_pcm = v;
		else if (k == "rates") range(v, '-', got.media_rate_lo, got.media_rate_hi);
		else if (k == "ch") range(v, ':', got.media_ch_lo, got.media_ch_hi);
		else if (k == "socket" && v.startsWith("tcp:127.0.0.1:")) {
			bool ok = false;
			const uint port = v.mid(14).toUInt(&ok);
			if (ok && port > 0 && port < 65536) got.media_port = quint16(port);
		} else if (k == "token") {
			got.media_token = v;
		}
	}
	if (got.media_port == 0 || got.media_token.isEmpty()) {
		got.media_port = 0;
		got.media_token.clear();
	}
	if (got.media_pcm.isEmpty() || got.media_rate_lo == 0 || got.media_ch_lo == 0) {
		got.media_pcm.clear();
		got.media_port = 0;
		got.media_token.clear();
	}
	out.media_pcm = got.media_pcm;
	out.media_rate_lo = got.media_rate_lo;
	out.media_rate_hi = got.media_rate_hi;
	out.media_ch_lo = got.media_ch_lo;
	out.media_ch_hi = got.media_ch_hi;
	out.media_port = got.media_port;
	out.media_token = got.media_token;
}

// OSC 99's answer to its query, ESC ] 99 ; i=<id>:p=? ; a=report,focus:... ST,
// the payload naming what the terminal does. The payload is required: the
// query itself has none, and a line that echoed it is not an answer.
static void scan_notify(const QByteArray &b, TermCaps &out) {
	const QByteArray head = QByteArrayLiteral("\033]99;i=qtty-query:p=?;");
	const int at = b.indexOf(head);
	if (at < 0) return;
	const int from = at + head.size();
	int end = from;
	while (end < b.size() && uchar(b[end]) != 0x1b && uchar(b[end]) != 0x07)
		++end;
	if (end == from || end >= b.size()) return;
	out.notify = true;
	for (const QByteArray &item : b.mid(from, end - from).split(':'))
		if (item.startsWith("a=") && item.mid(2).split(',').contains("report"))
			out.notify_report = true;
}

void scan_caps(const QByteArray &buf, TermCaps &out) {
	scan_notify(buf, out);
	scan_modkeys(buf, out);
	scan_media(buf, out);
	if (find_kitty(buf, 31)) out.kitty = true;
	if (find_kitty(buf, 32) && !find_kitty(buf, 33)) out.kitty_zlib = true;
	if (find_kitty(buf, 34, "r=1") && !find_kitty(buf, 33))
		out.kitty_frames = true;
	if (find_kitty(buf, 35) && !find_kitty(buf, 33)) out.kitty_shared = true;
	scan_kbd(buf, out);
	scan_tcap(buf, out);
	scan_osc_color(buf, QByteArrayLiteral("\033]11;rgb:"), out.bg_known, out.bg);
	scan_osc_color(buf, QByteArrayLiteral("\033]10;rgb:"), out.fg_known, out.fg);
	scan_osc4(buf, out);
	scan_winop(buf, out);
	scan_decrqm(buf, out);
	scan_da(buf, out);
}

bool caps_complete(const QByteArray &buf) {
	TermCaps probe;
	scan_da(buf, probe);
	return probe.answered;
}

// Everything in `buf` that is not part of an escape sequence, and the start of
// one that has not all arrived.
//
// This is the type-ahead rule, and it replaced a narrower one that kept only
// the bytes BEFORE the first ESC. That was safe and left the case this exists
// for: over a slow link the reply window is at its longest, which is exactly
// when somebody types ahead, and their keys arrive INTERLEAVED with the
// terminal's answers rather than in front of them.
//
// Escapes are dropped whether or not they are recognised, and that asymmetry
// is deliberate. Keeping an unrecognised escape would mean a terminal's reply
// -- or half of one, split across two reads -- reaching the application as
// input, which types garbage into somebody's document. Dropping it costs a
// typed arrow or function key in the few milliseconds of the query, which is
// the smaller loss and is stated rather than hidden.
//
// THE UNFINISHED ONE AT THE END IS KEPT, for the decoder to finish. It was
// dropped "for the same reason", and that did the very thing the reason is
// against: its other half arrived after the query was over, without the
// opener that made it a reply, and was typed. Seen in Qt's diagramscene
// example started in a busy kitty: the font box, which has the focus, read
// "DejaVu Sans Mono5635c455b257032...", the end of the XTGETTCAP answer.
QByteArray strip_escapes(const QByteArray &buf) {
	QByteArray out;
	int i = 0;
	while (i < buf.size()) {
		const unsigned char c = buf[i];
		if (c != 0x1b) { out += char(c); ++i; continue; }
		if (i + 1 >= buf.size()) return out + buf.mid(i);
		const char kind = buf[i + 1];
		int j = i + 2;
		if (kind == '[') {                         // CSI: ... final 0x40..0x7e
			while (j < buf.size() && (uchar(buf[j]) < 0x40 || uchar(buf[j]) > 0x7e))
				++j;
			if (j >= buf.size()) return out + buf.mid(i);
			i = j + 1;
		} else if (kind == ']' || kind == 'P' || kind == '_' || kind == '^'
		           || kind == 'X') {               // OSC/DCS/APC/PM/SOS: ... ST
			while (j < buf.size()) {
				if (uchar(buf[j]) == 0x07) break;              // BEL
				if (uchar(buf[j]) == 0x1b && j + 1 < buf.size()
				    && buf[j + 1] == '\\') { ++j; break; }     // ESC backslash
				++j;
			}
			if (j >= buf.size()) return out + buf.mid(i);
			i = j + 1;
		} else {
			i = i + 2;                             // SS3, or Alt and a letter
		}
	}
	return out;
}

static bool write_all(int fd, const QByteArray &bytes) {
	int off = 0;
	while (off < bytes.size()) {
		const ssize_t w = ::write(fd, bytes.constData() + off, bytes.size() - off);
		if (w <= 0) return false;
		off += int(w);
	}
	return true;
}

// WHETHER THE TMUX THE ENVIRONMENT NAMES IS REALLY THERE. $TMUX is inherited
// by everything started from a pane, a desktop terminal included, so a
// program in that terminal read it and wrapped its whole query for a
// multiplexer that was not between them: the terminal dropped the wrapper
// unread, nothing answered, and pictures were off in a terminal that draws
// them. $TERM cannot refute it, people giving tmux an xterm name.
//
// So whoever is on the other end is asked its name, XTVERSION, NOT wrapped:
// tmux answers for itself, "tmux 3.5a", and any other name means there is no
// tmux on this line. Measured 2026-12-10 with $TMUX set and stale: XTerm(398)
// and kitty(0.41.1), within 13 ms. Silence -- GNU screen, a tmux before it
// learned the query -- leaves the environment believed, as it always was.
//
// What arrives is handed back rather than consumed: a key typed meanwhile,
// or a late answer to an earlier question, belongs to the caller.
static QByteArray ask_name(int in_fd, int out_fd, int timeout_ms) {
	s_not_tmux = false;
	QByteArray buf;
	if (!inside_tmux() || !write_all(out_fd, QByteArrayLiteral("\033[>q")))
		return buf;
	QElapsedTimer clock;
	clock.start();
	while (buf.size() < 4096) {
		const int at = buf.indexOf("\033P>|");
		const int end = at < 0 ? -1 : buf.indexOf("\033\\", at);
		if (end >= 0) {
			s_not_tmux = !buf.mid(at + 4, end - at - 4).toLower().startsWith("tmux");
			buf.remove(at, end + 2 - at);
			break;
		}
		// Somebody answering more than was asked has nothing left to say.
		if (caps_complete(buf)) break;
		const qint64 left = qint64(timeout_ms) - clock.elapsed();
		if (left <= 0) break;
		pollfd p{};
		p.fd = in_fd;
		p.events = POLLIN;
		const int r = ::poll(&p, 1, int(qMin(left, qint64(50))));
		if (r < 0) break;
		if (r == 0) continue;
		char chunk[512];
		const ssize_t got = ::read(in_fd, chunk, sizeof(chunk));
		if (got <= 0) break;
		buf.append(chunk, int(got));
	}
	return buf;
}

TermCaps collect_caps(int in_fd, int out_fd, int timeout_ms, QByteArray *raw,
                      QByteArray *typed) {
	TermCaps caps;
	// After what `typed` holds already: the start of an answer may be in it.
	QByteArray buf = (typed ? *typed : QByteArray())
	                 + ask_name(in_fd, out_fd, timeout_ms);
	// See term_caps.h: everything before the first ESC is type-ahead, because
	// a reply cannot begin anywhere else.
	const auto keep_typed = [&typed](const QByteArray &buf) {
		if (typed) *typed = strip_escapes(buf);
	};
	// Wrapped inside tmux, or the query is answered by tmux itself: it is a
	// terminal too, and it answers device attributes while knowing nothing
	// about what it is sitting in. That reply would arrive as a measured
	// "this terminal has no graphics", which is worse than not asking --
	// the fence rule would then believe it.
	//
	// EXCEPT WHAT TMUX ANSWERS ITSELF, sent bare. First the ground pair. tmux answers OSC 11 and 10
	// itself, with the ground it draws the pane on -- the terminal's own,
	// learned from it, or the pane's style -- and that is the ground qtty
	// is drawn over. Wrapped, it reached nobody: tmux's passthrough is off
	// unless set, so the wrapper was eaten and every program in tmux had no
	// ground to mix a translucent shade with. Measured in tmux 3.5a under
	// xterm (8.800): a bare OSC 11 is answered at once, rgb:1c1c/1c1c/1c1c,
	// and qtty-negotiate reported "background not reported".
	//
	// Then the sizes: tmux answers 14t and 16t with the pane's area and the
	// terminal's cell (6x13 under that xterm). Wrapped they went unanswered
	// and the cell was "not reported" until the first resize, whose re-ask
	// has always gone bare.
	const QByteArray query = inside_tmux()
	    ? ground_query() + size_query() + tmux_wrap(caps_query(false))
	    : caps_query();
	// And whether it reads this machine's shared memory, which no name or
	// variable can say: only a terminal here, in the same namespace, finds
	// the object. Not asked over ssh, where the answer is known, nor through
	// tmux, where pictures are not paced and nothing says one was read.
	QByteArray shared;
	if (!inside_tmux() && !qEnvironmentVariableIsSet("SSH_CONNECTION")
	    && !qEnvironmentVariableIsSet("SSH_TTY"))
		shared = share_bytes("\0\0\0", 3);
	const bool asked = write_all(out_fd, shared.isEmpty()
	                                         ? query
	                                         : shared_query(shared) + query);
	if (!asked) {                          // cannot ask; assume nothing
		unshare_bytes(shared);
		return caps;
	}

	// Charged against a CLOCK rather than against the slices that happened
	// to expire. This budget was a counter decremented ONLY where poll()
	// returned nothing, so every slice that found bytes advanced the wall
	// clock and cost the budget nothing -- and the header's promise, "for at
	// most timeout_ms", was kept only while the terminal was silent.
	//
	// Measured through a socketpair: three bytes every 30 ms, which is the
	// shape of a held key repeating, held a 100 ms probe for **41.9
	// seconds**. Raising the timeout does not help, because the timeout was
	// never what bounded it -- the 4096-byte cap was, and it is reached one
	// slice at a time.
	//
	// What a user sees is worse than a slow start. This runs after resume(),
	// so the terminal is already in raw mode on the alternate screen with
	// nothing drawn, and ISIG is cleared -- so the screen is blank, and
	// Ctrl-C is not a signal while it lasts. It needs a terminal that does
	// not answer the fence, which this tree has already measured inside
	// tmux, plus any input arriving faster than the slice.
	QElapsedTimer clock;
	clock.start();
	while (buf.size() < 4096 && !caps_complete(buf)) {
		const qint64 left = qint64(timeout_ms) - clock.elapsed();
		if (left <= 0) break;
		pollfd p{};
		p.fd = in_fd;
		p.events = POLLIN;
		const int slice = left < 50 ? int(left) : 50;
		const int r = ::poll(&p, 1, slice);
		if (r < 0) break;
		if (r == 0) continue;
		char chunk[512];
		const ssize_t got = ::read(in_fd, chunk, sizeof(chunk));
		if (got <= 0) break;
		buf.append(chunk, int(got));
	}
	unshare_bytes(shared);
	if (raw) *raw = buf;
	keep_typed(buf);
	scan_caps(buf, caps);                         // whatever arrived still counts
	return caps;
}

} // namespace Qtty
