// suite_graphics -- section 17.3: encoders, negotiation, halfblock composite, overlays.
#include <QRandomGenerator>
#include <qtty/qtty.h>
#include "logged.h"
#include "src/graphics/kitty_diacritics.h"
#include "src/runtime/terminal_owner.h"
#include <functional>
#include <QtWidgets>
#include <QTextBlock>
#include <QTextFragment>
#include <QTextCursor>
#include <cstdio>
#include <iterator>

using namespace Qtty;

static int fails = 0;

// QRegion::contains(QRect) is NOT a containment test in Qt: it returns true
// for a rect that merely OVERLAPS the region -- measured, a one-cell region
// "contains" a 4x4 tile around it. Four checks written today used it meaning
// coverage and asserted far less than their wording claimed; the tell was a
// sabotage that failed to fire.
//
// Subtracting the region from the rect and asking whether anything is left is
// the real question.
static bool covers(const QRegion &r, const QRect &want) {
	return (QRegion(want) - r).isEmpty();
}
// The failure carries the condition that was false, not only the sentence.
// A message that cannot separate the hypotheses it will generate guarantees
// the guessing: twice in one day an assertion here had to be diagnosed by
// adding a temporary print, which is the proof that what it printed was not
// enough. Named by the beerssh session, which paid two container runs and
// three wrong theories for the same lesson.
#define CHECK(c, m) do { if (c) printf("PASS: %s\n", m); \
                         else { printf("FAIL: %s\n      condition: %s\n", \
                                       m, #c); ++fails; } } while (0)

// What Qt was told to SAY, kept rather than counted, for the checks that
// pin a diagnostic's wording. Same reason as the counter below: the
// handler is a plain function pointer, so the text lives in a file static.
static QString g_said;
static void keep_message(QtMsgType, const QMessageLogContext &,
                         const QString &m) {
	g_said = m;
}

// Counts what Qt says while a call is being made. A named function rather
// than a lambda because qInstallMessageHandler takes a plain function
// pointer, so a capture is not available anyway and the counter has to be a
// file static either way.
static int g_messages = 0;
static void count_message(QtMsgType, const QMessageLogContext &, const QString &) {
	++g_messages;
}

// ---- round trip: decode what the encoders emit, independently --------------
//
// project.md section 7.3 records the gap these close. The encoder checks in
// the suite below assert byte structure -- a header is present, a terminator
// is present, a size appears -- and byte structure cannot tell a well-formed
// stream from a correct one. An encoder emitting a syntactically perfect
// stream of the wrong pixels passes every one of them. So the bytes are
// parsed back to pixels here, by code that shares nothing with
// src/graphics/graphics.cpp, and the pixels are compared against the source.
//
// Every check below was confirmed able to fail, by breaking encode_sixel,
// encode_kitty_image and encode_iterm2 one at a time in a scratch copy of the
// tree and watching the round trip go red: a dropped sixel band, a sixel run
// length one too long, a green/blue swap in the sixel colour registers, a
// red/blue swap in the kitty RGBA payload, and an iTerm2 PNG shifted one
// column left. Four of the five leave every structural check in this file
// passing, which is the whole argument for the round trip existing.

// The fixture's six colours are all exact xterm-256 cube entries: every
// channel is one of the cube levels 0, 95, 135, 175, 215, 255, so Color's
// CIELAB match picks each of them back out of the palette unchanged and the
// sixel palette step costs nothing. That is what lets the sixel tolerance be
// 3 rather than 47 -- see the note beside it.
static const QRgb fixture_red     = qRgb(255,   0,   0);
static const QRgb fixture_blue    = qRgb(  0,   0, 255);
static const QRgb fixture_amber   = qRgb(255, 215,  95);
static const QRgb fixture_green   = qRgb(  0, 175,   0);
static const QRgb fixture_steel   = qRgb(135, 175, 215);
static const QRgb fixture_magenta = qRgb(215,   0, 215);

// A solid block round-trips through almost any encoder bug, so every part of
// this 13 x 14 image is doing a job:
//
//   - 13 x 14 is neither square nor a multiple of 6. A row/column
//     transposition therefore changes the raster dimensions, and the last
//     sixel band is a partial one -- rows 12 and 13 of a six-row band.
//   - Rows 0 to 4 are red for columns 0 to 5 and blue for 6 to 12: a vertical
//     edge inside a band, with runs of six and seven identical columns either
//     side. encode_sixel takes its "!" run-length path above three, so both
//     sides of the edge go through the RLE encoder.
//   - Row 5 is amber and row 6 is green. Those are the last row of band 0 and
//     the first row of band 1, so an off-by-one in the band arithmetic swaps
//     them, duplicates one or drops one.
//   - Rows 7 to 11, columns 0 to 6 are fully transparent: sixel's P2=1
//     untouched path, and a real alpha channel for kitty and for PNG.
//   - Rows 7 to 11, columns 7 to 12 are steel blue (135, 175, 215), whose
//     three channels are three different cube levels. A red/green or
//     red/blue channel swap moves it 40 or 80 units and cannot hide inside
//     the tolerance.
//   - Rows 12 and 13 are magenta with one green pixel at (2, 12). Its
//     transpose (12, 2) sits inside the blue block, so a decoder or an
//     encoder reading x for y puts blue where green belongs.
static QImage round_trip_fixture() {
	QImage img(13, 14, QImage::Format_ARGB32);
	img.fill(Qt::transparent);
	for (int y = 0; y <= 4; ++y)
		for (int x = 0; x < img.width(); ++x)
			img.setPixel(x, y, x < 6 ? fixture_red : fixture_blue);
	for (int x = 0; x < img.width(); ++x) {
		img.setPixel(x, 5, fixture_amber);
		img.setPixel(x, 6, fixture_green);
	}
	for (int y = 7; y <= 11; ++y)
		for (int x = 7; x < img.width(); ++x)
			img.setPixel(x, y, fixture_steel);
	for (int y = 12; y <= 13; ++y)
		for (int x = 0; x < img.width(); ++x)
			img.setPixel(x, y, fixture_magenta);
	img.setPixel(2, 12, fixture_green);
	return img;
}

// A pixel buffer reconstructed from a sixel stream. A pixel no band ever
// painted stays 0 -- alpha zero -- because that is what P2=1 means: untouched
// is transparent, not black.
struct SixelImage {
	int w = 0, h = 0;
	bool ok = false;                              // ST reached, stream understood
	QVector<QRgb> px;
	QRgb at(int x, int y) const { return px[y * w + x]; }
};

// Parse the subset of DEC sixel that encode_sixel emits: the DCS header, the
// raster attributes, "#c;2;r;g;b" register definitions and "#c" selections,
// "!n" run lengths, "$" carriage return within a band, "-" band advance, ST.
// Anything else means the stream is not what this encoder is documented to
// produce, and the parse is refused rather than half-decoded.
static SixelImage decode_sixel(const QByteArray &in) {
	SixelImage img;
	int p = 0;
	const auto literal = [&](const char *s) {
		const QByteArray want(s);
		if (in.mid(p, want.size()) != want) return false;
		p += want.size();
		return true;
	};
	const auto number = [&] {
		int v = -1;
		while (p < in.size() && in[p] >= '0' && in[p] <= '9')
			v = (v < 0 ? 0 : v) * 10 + (in[p++] - '0');
		return v;
	};
	const auto semicolon = [&] {
		if (p < in.size() && in[p] == ';') { ++p; return true; }
		return false;
	};

	if (!literal("\033P0;1;0q") || !literal("\""))  return img;
	if (number() < 0 || !semicolon())               return img;   // pan
	if (number() < 0 || !semicolon())               return img;   // pad
	const int w = number();
	if (!semicolon())                               return img;
	const int h = number();
	if (w <= 0 || h <= 0)                           return img;
	img.w = w;
	img.h = h;
	img.px.fill(0, w * h);

	QVector<QRgb> reg(256, 0);
	int color = 0, x = 0, band = 0;
	const auto put = [&](char c, int count) {
		const int bits = c - 63;                  // '?' is six zero bits
		for (int i = 0; i < count; ++i, ++x) {
			if (x >= w) continue;                 // past the raster: discard
			for (int dy = 0; dy < 6; ++dy)
				if ((bits & (1 << dy)) && band + dy < h)
					img.px[(band + dy) * w + x] = reg[color];
		}
	};

	while (p < in.size()) {
		const char c = in[p];
		if (c == '\033') { img.ok = literal("\033\\"); break; }
		if (c == '#') {
			++p;
			const int n = number();
			if (n < 0 || n > 255) return img;
			if (p < in.size() && in[p] == ';') {  // a definition, not a select
				++p;
				const int space = number();       // 2 = RGB, and in percent
				if (!semicolon()) return img;
				const int r = number();
				if (!semicolon()) return img;
				const int g = number();
				if (!semicolon()) return img;
				const int b = number();
				if (space != 2 || r < 0 || g < 0 || b < 0) return img;
				reg[n] = qRgb(r * 255 / 100, g * 255 / 100, b * 255 / 100);
			}
			color = n;                            // selecting does not move x
			continue;
		}
		if (c == '$') { x = 0; ++p; continue; }           // return within band
		if (c == '-') { x = 0; band += 6; ++p; continue; } // next band
		if (c == '!') {
			++p;
			const int n = number();
			if (n <= 0 || p >= in.size() || in[p] < '?' || in[p] > '~') return img;
			put(in[p++], n);
			continue;
		}
		if (c >= '?' && c <= '~') { put(c, 1); ++p; continue; }
		return img;
	}
	return img;
}

// The payloads of a kitty APC chain, concatenated in the order sent.
struct KittyStream {
	QByteArray ctrl;                              // the first chunk's keys
	QByteArray payload;                           // every chunk's payload
	int chunks = 0;
	bool ok = false;
};

// Walk the chain. A continuation chunk carries nothing but its m= key, so
// anything else in one means the chain was not built the way the protocol
// says, and the stream is refused rather than silently half-decoded. `more` is
// what a frame edit's say beside it, which kitty wants there.
static KittyStream split_kitty(const QByteArray &in,
                               const QByteArray &more = QByteArray()) {
	KittyStream s;
	int p = 0;
	while (p < in.size()) {
		if (in.mid(p, 3) != "\033_G") return s;
		p += 3;
		const int semi = in.indexOf(';', p);
		const int st = in.indexOf("\033\\", p);
		if (semi < 0 || st < 0 || semi > st) return s;
		const QByteArray ctrl = in.mid(p, semi - p);
		if (s.chunks == 0) s.ctrl = ctrl;
		else if (ctrl != more + "m=1" && ctrl != more + "m=0") return s;
		s.payload += in.mid(semi + 1, st - semi - 1);
		++s.chunks;
		p = st + 2;
	}
	s.ok = s.chunks > 0;
	return s;
}

// One comma-separated k=v out of a kitty control block, or -1.
static int kitty_key(const QByteArray &ctrl, const char *key) {
	const QList<QByteArray> keys = ctrl.split(',');
	for (const QByteArray &kv : keys) {
		const int eq = kv.indexOf('=');
		if (eq > 0 && kv.left(eq) == key) return kv.mid(eq + 1).toInt();
	}
	return -1;
}

// The strong comparison, with no tolerance at all: kitty carries raw RGBA and
// iTerm2 carries PNG, and both are lossless. Returns -1 for a size
// disagreement, otherwise the number of pixels that differ. A pixel that is
// fully transparent on both sides has no colour to disagree about, since PNG
// is free to store anything under an alpha of zero.
static int exact_mismatches(const QImage &want, const QImage &got) {
	if (want.size() != got.size()) return -1;
	int wrong = 0;
	for (int y = 0; y < want.height(); ++y)
		for (int x = 0; x < want.width(); ++x) {
			const QRgb a = want.pixel(x, y), b = got.pixel(x, y);
			if (qAlpha(a) == 0 && qAlpha(b) == 0) continue;
			if (a != b) ++wrong;
		}
	return wrong;
}

int suite_graphics() {

	fails = 0;
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();

	// ---- negotiation (env-driven, restored afterwards) ----
	{
		auto save = [](const char *k) { return qgetenv(k); };
		QByteArray old_kitty = save("KITTY_WINDOW_ID"), old_term = save("TERM"),
		           old_prog = save("TERM_PROGRAM");
		auto setenvs = [](QByteArray k, QByteArray t, QByteArray p) {
			if (k.isEmpty()) qunsetenv("KITTY_WINDOW_ID"); else qputenv("KITTY_WINDOW_ID", k);
			if (t.isEmpty()) qunsetenv("TERM"); else qputenv("TERM", t);
			if (p.isEmpty()) qunsetenv("TERM_PROGRAM"); else qputenv("TERM_PROGRAM", p);
		};
		setenvs("1", "xterm-kitty", "");
		CHECK(detect_graphics_mode() == Capabilities::KittyAlpha, "kitty -> KittyAlpha");
		setenvs("", "xterm-ghostty", "");
		CHECK(detect_graphics_mode() == Capabilities::KittyAlpha, "ghostty -> KittyAlpha");
		setenvs("", "xterm-256color", "iTerm.app");
		CHECK(detect_graphics_mode() == Capabilities::ITerm2, "iTerm -> ITerm2");
		setenvs("", "foot", "");
		CHECK(detect_graphics_mode() == Capabilities::Sixel, "foot -> Sixel");
		// THE FOUR THE SHORT-CIRCUIT HID. `foot` above is the third test in
		// its own condition, so reaching it means `sixel` and `mlterm` were
		// both false and `mintty` was never evaluated at all -- branch
		// coverage named exactly those three as never taken, and wezterm's
		// line with them. Each is a terminal somebody uses, and the tier is
		// what decides whether their pictures are pixels or blocks.
		setenvs("", "xterm-sixel", "");
		CHECK(detect_graphics_mode() == Capabilities::Sixel,
		      "a TERM naming sixel -> Sixel");
		setenvs("", "mlterm", "");
		CHECK(detect_graphics_mode() == Capabilities::Sixel,
		      "mlterm -> Sixel");
		setenvs("", "xterm-256color", "mintty");
		CHECK(detect_graphics_mode() == Capabilities::Sixel,
		      "mintty -> Sixel, which is read from TERM_PROGRAM rather than"
		      " from TERM");
		// Kitty rather than KittyAlpha, which is the distinction the branch
		// exists for: wezterm speaks the protocol and does not blend alpha
		// over text, so assuming it did would be a guess in the expensive
		// direction.
		setenvs("", "xterm-256color", "WezTerm");
		CHECK(detect_graphics_mode() == Capabilities::Kitty,
		      "wezterm -> Kitty and not KittyAlpha, the protocol without"
		      " alpha over text");
		setenvs("", "xterm-256color", "");
		CHECK(detect_graphics_mode() == Capabilities::Halfblocks, "plain xterm -> Halfblocks");
		// $TERM=beerssh used to be a special case returning KittyAlpha --
		// "provisional until beerssh publishes its capability set". It is
		// gone, and this asserts the absence rather than deleting the case
		// quietly.
		//
		// Two reasons it had to go. This function is now reached only when
		// the terminal answered NOTHING, so every branch is a guess -- and
		// that one said yes to kitty on behalf of a terminal that had just
		// proved silent, which is the direction that costs a screenful of
		// escape sequences. It also assumed ALPHA over text, which beerssh
		// never claimed and the protocol has no query for.
		//
		// It is unnecessary too: beerssh answers the kitty query, so the
		// measured path decides and never reaches here. Verified against the
		// real terminal, not only here -- graphics on gives Kitty, and
		// --term-features=none gives half-blocks.
		setenvs("", "beerssh", "");
		CHECK(detect_graphics_mode() == Capabilities::Halfblocks,
		      "a silent terminal gets no tier from its name alone");
		qputenv("QTTY_GRAPHICS", "sixel");
		CHECK(detect_graphics_mode() == Capabilities::Sixel,
		      "QTTY_GRAPHICS override beats TERM heuristics");
		qputenv("QTTY_GRAPHICS", "none");
		CHECK(detect_graphics_mode() == Capabilities::NoGraphics,
		      "QTTY_GRAPHICS=none disables graphics");

		// EVERY VALUE THE OVERRIDE ACCEPTS. Two of the six were checked --
		// sixel above and none -- and this is a knob a person types on a
		// command line to work around a terminal qtty has misread, so the
		// spelling it accepts is part of the interface rather than an
		// implementation detail. project.md's own worked example uses one
		// of the four that had never been tried.
		{
			const struct { const char *set; Capabilities::GraphicsMode mode;
			} forced[] = {
				{ "none",        Capabilities::NoGraphics },
				{ "halfblocks",  Capabilities::Halfblocks },
				{ "sixel",       Capabilities::Sixel      },
				{ "iterm2",      Capabilities::ITerm2     },
				{ "kitty",       Capabilities::Kitty      },
				{ "kitty-alpha", Capabilities::KittyAlpha },
			};
			QStringList wrong;
			for (const auto &f : forced) {
				qputenv("QTTY_GRAPHICS", f.set);
				if (detect_graphics_mode() != f.mode)
					wrong << QLatin1String(f.set);
			}
			if (!wrong.isEmpty())
				printf("info: QTTY_GRAPHICS values that did not take: %s\n",
				       qPrintable(wrong.join(QStringLiteral(", "))));
			CHECK(wrong.isEmpty() && sizeof(forced) / sizeof(forced[0]) == 6,
			      "each of the six values QTTY_GRAPHICS accepts selects the "
			      "tier it names");

			// And a value it does NOT accept falls back to detection rather
			// than to a tier of its own. A typo on a command line should
			// leave the terminal working, not silently disable pictures --
			// and this direction had never been taken either: every value
			// the suite set matched something.
			qputenv("QTTY_GRAPHICS", "purple");
			CHECK(detect_graphics_mode() == Capabilities::Halfblocks,
			      "and a value it does not know is ignored, leaving the "
			      "terminal detected as it would be with no override");
		}
		qunsetenv("QTTY_GRAPHICS");
		setenvs(old_kitty, old_term, old_prog);
	}

	// ---- sixel encoder: structure ----
	{
		QImage img(12, 12, QImage::Format_ARGB32);
		img.fill(Qt::transparent);
		for (int y = 0; y < 6; ++y)
			for (int x = 0; x < 12; ++x) img.setPixel(x, y, qRgb(255, 0, 0));
		for (int y = 6; y < 12; ++y)
			for (int x = 0; x < 12; ++x) img.setPixel(x, y, qRgb(0, 0, 255));
		QByteArray six = encode_sixel(img);
		CHECK(six.startsWith("\033P0;1;0q"), "sixel DCS header with P2=1 transparency");
		CHECK(six.endsWith("\033\\"), "sixel ST terminator");
		CHECK(six.contains("\"1;1;12;12"), "sixel raster attributes carry size");
		CHECK(six.count('#') >= 4, "sixel defines and selects colour registers");
		CHECK(six.contains('-'), "sixel band separators present");
		CHECK(six.contains('!'), "sixel RLE used for runs");
	}

	// ---- kitty encoder: chunking + upload-once helpers ----
	{
		QImage img(64, 64, QImage::Format_RGBA8888);
		img.fill(QColor(10, 200, 50, 255));
		QByteArray k = encode_kitty_image(7, img);
		CHECK(k.startsWith("\033_G"), "kitty APC introducer");
		CHECK(k.contains("a=T") && k.contains("f=32") && k.contains("i=7"),
		      "kitty transmit-and-display control keys");
		CHECK(k.contains("s=64") && k.contains("v=64"), "kitty dimensions");
		// C=1 ON EVERY DISPLAY (8.807): kitty otherwise moves the cursor past
		// the picture, and one that reaches the right edge or the bottom
		// wraps or scrolls the screen -- measured, a RasterWidget's picture
		// scrolled the status line under it away on every frame.
		const auto controls = [](const QByteArray &b) {
			return b.mid(3, b.indexOf(';') - 3).split(',');
		};
		CHECK(controls(k).contains("C=1")
		          && controls(kitty_place(7)).contains("C=1")
		          && controls(encode_kitty_tile(7, 2, img)).contains("C=1"),
		      "a kitty picture leaves the cursor where it was (C=1), so one at"
		      " the screen's edge cannot scroll it");
		// THE CHUNK FLAGS ARE A SEQUENCE AND `contains` CANNOT READ ONE.
		// This check was `k.contains(",m=1") && k.contains("m=0")`, and
		// the sabotage that inverts the flag on every chunk -- last says
		// m=1, the rest m=0 -- left it GREEN: both substrings are still
		// somewhere in the stream, in exactly the wrong places. The
		// harness reported "the named check PASSED against broken code",
		// which is what it is for.
		//
		// What matters is positional: kitty reads m=1 as "more follows"
		// and m=0 as "that was the last", so every chunk but the final one
		// must say m=1 and the final one m=0. Inverted, a terminal stops
		// after the first chunk and waits for ever after the last, which
		// is every image over 4096 payload bytes -- every photograph and
		// every sticker of any size -- and the bytes still look well
		// formed.
		//
		// Read by splitting on the APC introducer, since each chunk is
		// `ESC _ G <keys> ; <payload> ESC \`. The head before the first
		// introducer is empty and dropped.
		// QByteArray::split takes a CHAR, so the introducer is found by
		// splitting on the escape byte and keeping the pieces that open
		// with `_G`. The terminator's piece opens with a backslash and is
		// dropped by the same test.
		QList<QByteArray> chunks;
		for (const QByteArray &piece : k.split('\033'))
			if (piece.startsWith("_G")) chunks.append(piece.mid(2));
		int wrong_flag = 0;
		for (int i = 0; i < chunks.size(); ++i) {
			const int semi = chunks.at(i).indexOf(';');
			const QByteArray keys = semi < 0 ? chunks.at(i)
			                                 : chunks.at(i).left(semi);
			const bool last = i + 1 == chunks.size();
			if (last ? !keys.contains("m=0") : !keys.contains("m=1"))
				++wrong_flag;
		}
		printf("info: the kitty upload is %lld chunk(s), %d with the wrong"
		       " m= flag\n", (long long)chunks.size(), wrong_flag);
		CHECK(chunks.size() > 1 && wrong_flag == 0,
		      "payload > 4096 chunks with m=1/m=0, in that ORDER -- every"
		      " chunk but the last saying more follows, which `contains`"
		      " cannot tell from the reverse");
		QByteArray place = kitty_place(7);
		CHECK(place.size() < 40 && place.contains("a=p") && place.contains("i=7"),
		      "re-place by id is ~30 bytes (upload-once)");
		CHECK(kitty_delete_all().contains("a=d"), "delete-all helper");
	}

	// ---- iTerm2 encoder ----
	{
		QImage img(20, 20, QImage::Format_ARGB32);
		img.fill(Qt::green);
		QByteArray it = encode_iterm2(img, 4, 2);
		CHECK(it.startsWith("\033]1337;File=inline=1"), "iTerm2 OSC header");
		CHECK(it.contains("width=4") && it.contains("height=2"), "iTerm2 cell sizing");
		CHECK(it.endsWith("\a"), "iTerm2 BEL terminator");
	}

	// ---- round trip: sixel ----
	//
	// The tolerance is 3 per channel, and it is a measurement rather than a
	// fudge. The fixture's colours are exact xterm-256 cube entries, so the
	// palette step is lossless for them and the only lossy step left is the
	// register definition, which DEC specifies in percent. encode_sixel writes
	// v * 100 / 255 and this decoder reads back v * 255 / 100, both
	// truncating; over the six levels the fixture uses -- 0, 95, 135, 175,
	// 215, 255 -- the residuals are 0, 1, 3, 2, 1, 0. So 3 is the worst the
	// round trip can honestly produce and anything above it is a real
	// disagreement. A colour off the cube would need about 47, half the
	// widest gap between cube levels, and a tolerance that wide hides a
	// swapped channel -- which is why the fixture does not use one.
	{
		const QImage src = round_trip_fixture();
		const SixelImage dec = decode_sixel(encode_sixel(src));
		const bool geometry = dec.ok && dec.w == src.width()
		                   && dec.h == src.height();
		CHECK(geometry, "sixel round-trip: stream parses, raster attributes say 13x14");

		int untouched_wrong = 0, painted_wrong = 0, worst = 0;
		if (geometry)
			for (int y = 0; y < src.height(); ++y)
				for (int x = 0; x < src.width(); ++x) {
					const QRgb want = src.pixel(x, y), got = dec.at(x, y);
					const bool opaque = qAlpha(want) >= 128;
					if (!opaque && qAlpha(got) != 0) ++untouched_wrong;
					else if (opaque && qAlpha(got) == 0) ++painted_wrong;
					else if (opaque)
						worst = qMax(worst, qMax(qAbs(qRed(want)   - qRed(got)),
						             qMax(qAbs(qGreen(want) - qGreen(got)),
						                  qAbs(qBlue(want)  - qBlue(got)))));
				}
		CHECK(geometry && untouched_wrong == 0,
		      "sixel round-trip: transparent source pixels stay unpainted (P2=1)");
		// Printed because it sits exactly ON the tolerance, which is the shape
		// worth checking rather than assuming: a limit that the code just
		// meets is either a real bound or a number somebody raised until the
		// check passed. Here it is a real bound. Sixel states a colour as
		// three PERCENTAGES, so a channel round-trips through a scale of 101
		// values -- 255/100 is 2.55 per step, and truncating rather than
		// rounding puts the worst case at 3. It cannot do better without
		// leaving sixel's own colour space.
		printf("info: worst channel error in the mosaic is %d of a tolerated 3"
		       " (sixel states colour in percent: 255/100 per step)\n", worst);
		CHECK(geometry && painted_wrong == 0 && worst <= 3,
		      "sixel round-trip: every opaque pixel within 3/255 of the source");

		// Named on its own because an off-by-one in the band arithmetic is
		// the sixel bug, and "row 5 is amber, row 6 is green" says which end
		// moved where a whole-image count only says a pixel is wrong.
		const auto within = [](QRgb got, QRgb want) {
			return qAlpha(got) != 0 && qAbs(qRed(got)   - qRed(want))   <= 3
			                        && qAbs(qGreen(got) - qGreen(want)) <= 3
			                        && qAbs(qBlue(got)  - qBlue(want))  <= 3;
		};
		CHECK(geometry && within(dec.at(6, 5), fixture_amber)
		      && within(dec.at(6, 6), fixture_green),
		      "sixel round-trip: band-boundary stripes stay on rows 5 and 6");
	}

	// ---- sixel colours OFF the xterm-256 cube ----
	//
	// The fixture above is built from exact cube entries, which makes the
	// palette step lossless for it -- so it cannot see a quantiser at all,
	// and its own comment says a colour off the cube "would need about 47".
	// That is a real cost and it was being paid: the encoder snapped every
	// colour to the cube, which the TEXT path must do and this one need not,
	// a sixel register carrying arbitrary RGB. Measured against the real
	// quantiser before the change: over the default Qt palette, Highlight --
	// what every selection is drawn in -- came back 48 off per channel, and
	// over sRGB sampled every 8 the mean error was 28.6 and the worst 96.
	//
	// The tolerance is 3 and is the same bound the mosaic derives, now
	// covering EVERY colour rather than the cube's own: with the image's
	// colours in the registers the only lossy step left is DEC's percent
	// scale, and max over all 256 levels of |v - (v*100/255)*255/100| is 3.
	// So this check discriminates -- 3 passes with exact registers and
	// cannot pass with the cube, which puts these colours 24 to 48 out.
	{
		QImage src(8, 8, QImage::Format_ARGB32);
		const QRgb off_cube[] = { qRgb(0x30, 0x8c, 0xc6),   // QPalette::Highlight
		                          qRgb(0x28, 0xc8, 0x5a),   // the screen probe's marker
		                          qRgb(0x7f, 0x40, 0x11),
		                          qRgb(0xef, 0xef, 0xef) }; // QPalette::Window
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 8; ++x)
				src.setPixel(x, y, off_cube[(x / 2) & 3]);

		const SixelImage dec = decode_sixel(encode_sixel(src));
		int worst_off = 0;
		if (dec.ok)
			for (int y = 0; y < 8; ++y)
				for (int x = 0; x < 8; ++x) {
					const QRgb want = src.pixel(x, y), got = dec.at(x, y);
					worst_off = qMax(worst_off,
					    qMax(qAbs(qRed(want)   - qRed(got)),
					    qMax(qAbs(qGreen(want) - qGreen(got)),
					         qAbs(qBlue(want)  - qBlue(got)))));
				}
		printf("info: worst channel error for off-cube colours is %d"
		       " (the cube put these 24 to 48 out)\n", worst_off);
		CHECK(dec.ok && worst_off <= 3,
		      "sixel: colours off the xterm-256 cube survive, registers being"
		      " arbitrary RGB");
	}

	// The other branch. There are 256 registers, so an image with more
	// colours than that cannot be sent exactly and shares them out -- which is
	// the branch a photograph takes, and the one that would otherwise go
	// unexercised, the fixtures above all being small. By what this picture
	// holds: the xterm cube, which took no notice of it, put the same colours
	// up to 60 out.
	{
		QImage src(32, 32, QImage::Format_ARGB32);
		int distinct = 0;
		QSet<QRgb> seen;
		for (int y = 0; y < 32; ++y)
			for (int x = 0; x < 32; ++x) {
				const QRgb v = qRgb(x * 8, y * 8, (x * y) % 256);
				src.setPixel(x, y, v);
				seen.insert(v);
			}
		distinct = seen.size();

		const SixelImage dec = decode_sixel(encode_sixel(src));
		int unpainted = 0, worst_many = 0;
		if (dec.ok && dec.w == 32 && dec.h == 32)
			for (int y = 0; y < 32; ++y)
				for (int x = 0; x < 32; ++x) {
					const QRgb want = src.pixel(x, y), got = dec.at(x, y);
					if (qAlpha(got) == 0) { ++unpainted; continue; }
					worst_many = qMax(worst_many,
					    qMax(qAbs(qRed(want)   - qRed(got)),
					    qMax(qAbs(qGreen(want) - qGreen(got)),
					         qAbs(qBlue(want)  - qBlue(got)))));
				}
		printf("info: %d distinct colours share the registers,"
		       " worst channel error %d\n", distinct, worst_many);
		CHECK(distinct > 256 && dec.ok && dec.w == 32 && dec.h == 32
		      && unpainted == 0 && worst_many <= 24,
		      "sixel: more colours than registers share them, near to their"
		      " own and every pixel still painted");
	}

	// A GRADIENT, which has fewer colours than there are registers and was
	// sent through the cube all the same, that halving the registers: a sky in
	// three bands, forty out.
	{
		QImage sky(24, 200, QImage::Format_ARGB32);
		for (int y = 0; y < 200; ++y)
			for (int x = 0; x < 24; ++x)
				sky.setPixel(x, y, qRgb(90 + y * 60 / 199, 150 + y * 50 / 199,
				                        220 + y * 25 / 199));
		const SixelImage dec = decode_sixel(encode_sixel(sky));
		int worst = dec.ok ? 0 : 255;
		QSet<QRgb> shades;
		if (dec.ok)
			for (int y = 0; y < 200; ++y) {
				const QRgb want = sky.pixel(5, y), got = dec.at(5, y);
				shades.insert(got);
				worst = qMax(worst, qMax(qAbs(qRed(want) - qRed(got)),
				        qMax(qAbs(qGreen(want) - qGreen(got)),
				             qAbs(qBlue(want) - qBlue(got)))));
			}
		printf("info: a sky from top to bottom in %d shade(s), worst channel"
		       " error %d\n", int(shades.size()), worst);
		CHECK(shades.size() >= 6 && worst <= 8,
		      "sixel: a gradient of few colours keeps its steps");
	}

	// The other half of the pair. The check above proves the encoder is
	// still CORRECT about colour; this one proves it is still an
	// OPTIMISATION, and neither implies the other -- the first version of
	// this fix sent every image's own colours, passed every correctness
	// check, and took the sixel frame from 284652 bytes to 484965.
	//
	// A dense cluster of near-identical greys is what antialiased text is
	// made of, and it is where sending the colours exactly costs most and
	// gains least. The encoder is meant to notice: where sending near shades as
	// one at least halves the register count it does. So the stream must define
	// far fewer registers than the image has colours the wire could tell apart.
	{
		QImage grey(200, 60, QImage::Format_ARGB32);
		QSet<QRgb> wire;
		for (int y = 0; y < 60; ++y)
			for (int x = 0; x < 200; ++x) {
				const int v = 40 + ((x / 2) % 101) * 2;
				grey.setPixel(x, y, qRgb(v, v, v));
				// what the wire itself can tell apart: three percentages
				wire.insert(qRgb(v * 100 / 255, v * 100 / 255, v * 100 / 255));
			}
		const QByteArray six = encode_sixel(grey);
		const int defined = six.count(";2;");   // one per register definition
		printf("info: %d greys the wire can separate, sent in %d register(s)\n",
		       int(wire.size()), defined);
		CHECK(wire.size() > 40 && defined > 0 && defined * 2 < wire.size(),
		      "sixel: a dense colour cluster is quantised rather than sent"
		      " one register per shade");
	}

	// ---- round trip: kitty ----
	{
		const QImage src = round_trip_fixture();
		const KittyStream s = split_kitty(encode_kitty_image(3, src));
		const auto b64 = QByteArray::fromBase64Encoding(s.payload,
		        QByteArray::AbortOnBase64DecodingErrors);
		const int sw = kitty_key(s.ctrl, "s"), sv = kitty_key(s.ctrl, "v");
		const bool raw = s.ok && kitty_key(s.ctrl, "f") == 32
		    && b64.decodingStatus == QByteArray::Base64DecodingStatus::Ok
		    && sw == src.width() && sv == src.height()
		    && b64.decoded.size() == sw * sv * 4;
		CHECK(raw, "kitty round-trip: f=32 payload is s*v*4 base64 RGBA bytes");
		CHECK(raw && exact_mismatches(src,
		          QImage(reinterpret_cast<const uchar *>(b64.decoded.constData()),
		                 sw, sv, QImage::Format_RGBA8888)) == 0,
		      "kitty round-trip: every pixel exact, alpha included");

		// The same over a payload big enough to be chunked: 48 x 40 of RGBA
		// is 10240 base64 bytes, three chunks of 4096. Reassembling them out
		// of order, or losing one, leaves a stream that still carries a
		// header, a terminator and the right m= keys.
		QImage wide(48, 40, QImage::Format_ARGB32);
		for (int y = 0; y < wide.height(); ++y)
			for (int x = 0; x < wide.width(); ++x)
				wide.setPixel(x, y, qRgb(x * 5, y * 6, (x * 3 + y * 7) & 0xFF));
		const KittyStream big = split_kitty(encode_kitty_image(4, wide));
		const auto wb = QByteArray::fromBase64Encoding(big.payload,
		        QByteArray::AbortOnBase64DecodingErrors);
		const bool chunked = big.ok && big.chunks == 3
		    && wb.decodingStatus == QByteArray::Base64DecodingStatus::Ok
		    && wb.decoded.size() == 48 * 40 * 4;
		CHECK(chunked, "kitty round-trip: 48x40 arrives as three reassembled chunks");
		CHECK(chunked && exact_mismatches(wide,
		          QImage(reinterpret_cast<const uchar *>(wb.decoded.constData()),
		                 48, 40, QImage::Format_RGBA8888)) == 0,
		      "kitty round-trip: chunk order preserved, every pixel exact");

		// COMPRESSED (o=z), for a terminal that answered the compressed
		// query. The payload is a bare zlib stream -- qCompress() puts a
		// four-byte length in front, which kitty would read as the stream's
		// header -- so the length is put back here to inflate it.
		const KittyStream z = split_kitty(encode_kitty_image(4, wide, 0, true));
		const QByteArray zb = QByteArray::fromBase64(z.payload);
		const quint32 n = quint32(48 * 40 * 4);
		QByteArray framed;
		framed.append(char(n >> 24)).append(char(n >> 16))
		      .append(char(n >> 8)).append(char(n));
		const QByteArray inflated = qUncompress(framed + zb);
		const bool zok = z.ok && z.ctrl.split(',').contains("o=z")
		    && inflated.size() == int(n);
		CHECK(zok && exact_mismatches(wide,
		          QImage(reinterpret_cast<const uchar *>(inflated.constData()),
		                 48, 40, QImage::Format_RGBA8888)) == 0,
		      "kitty compressed: o=z, and the bare zlib stream inflates to"
		      " every pixel exact");
		CHECK(!split_kitty(encode_kitty_image(4, wide)).ctrl.split(',')
		           .contains("o=z"),
		      "and a terminal that did not say it inflates gets raw pixels");
		QImage flat(48, 40, QImage::Format_ARGB32);
		flat.fill(qRgb(30, 60, 90));
		const KittyStream zt = split_kitty(encode_kitty_tile(5, 1, flat, true));
		const KittyStream rt = split_kitty(encode_kitty_tile(5, 1, flat));
		CHECK(zt.ok && zt.ctrl.split(',').contains("o=z")
		          && zt.payload.size() * 20 < rt.payload.size(),
		      "a pixel tile is compressed the same way, a flat one to under"
		      " a twentieth");
	}

	// A FRAME EDIT OF MORE THAN ONE CHUNK. Kitty takes a later chunk that says
	// only m= as more of an upload, and the picture became the part that had
	// changed: every video and game over ssh.
	{
		QImage part(48, 40, QImage::Format_ARGB32);
		for (int y = 0; y < part.height(); ++y)
			for (int x = 0; x < part.width(); ++x)
				part.setPixel(x, y, qRgba(x * 5, y * 6, (x * 3 + y * 7) & 0xFF,
				                          255 - x));
		const QByteArray out = encode_kitty_frame_edit(9, part, QPoint(3, 4));
		const KittyStream s = split_kitty(out, "a=f,r=1,X=1,q=2,i=9,");
		const KittyStream paced = split_kitty(
		    encode_kitty_frame_edit(9, part, QPoint(3, 4), false, true),
		    "a=f,r=1,X=1,i=9,");
		const QByteArray raw = QByteArray::fromBase64(s.payload);
		CHECK(s.ok && s.chunks == 3 && raw.size() == 48 * 40 * 4
		      && exact_mismatches(part,
		             QImage(reinterpret_cast<const uchar *>(raw.constData()),
		                    48, 40, QImage::Format_RGBA8888)) == 0,
		      "a kitty frame edit says in every chunk which picture it edits");
		CHECK(paced.ok && paced.chunks == 3 && !paced.ctrl.contains("q=2"),
		      "and one to be answered silences none of them");
	}

	// ---- round trip: iTerm2 ----
	{
		const QImage src = round_trip_fixture();
		const QByteArray it = encode_iterm2(src, 7, 3);
		const int colon = it.indexOf(':');
		const auto b64 = QByteArray::fromBase64Encoding(
		        it.mid(colon + 1, it.size() - colon - 2),
		        QByteArray::AbortOnBase64DecodingErrors);
		QImage got;
		const bool decoded = colon > 0
		    && b64.decodingStatus == QByteArray::Base64DecodingStatus::Ok
		    && b64.decoded.startsWith("\211PNG\r\n\032\n")
		    && got.loadFromData(b64.decoded, "PNG");
		CHECK(decoded && got.size() == src.size(),
		      "iTerm2 round-trip: payload is a 13x14 PNG");
		CHECK(decoded && exact_mismatches(src,
		          got.convertToFormat(QImage::Format_ARGB32)) == 0,
		      "iTerm2 round-trip: every pixel exact, alpha included");
	}

	// ---- rasterizer ----
	{
		CellBuffer b(8, 2);
		b.text(1, 0, QStringLiteral("Hi"), Color::rgb(qRgb(255, 0, 0)));
		QImage px = rasterize(b, QGuiApplication::font(),
		                      TerminalGround::unanswered());
		CHECK(px.size() == QSize(8 * cw, 2 * ch), "rasterizer emits cols*cw x rows*ch");
		{
			// A WIDE cluster through the rasteriser, which nothing had sent
			// it: the background fill for a cell is cw wide for an ordinary
			// one and twice that for a wide one, and only the narrow case had
			// ever run. A wide glyph filled to one cell leaves half of itself
			// standing on the previous cell's colour.
			CellBuffer w(6, 1);
			w.put_cluster(0, 0, QStringLiteral("\u6f22"));
			w.at(0, 0).bg = Color::rgb(qRgb(0, 0, 200));
			const QImage wide = rasterize(w, QGuiApplication::font(),
			                              TerminalGround::unanswered());
			// Sampled at the far edge of the SECOND cell, which is the half
			// that a width of one would leave unpainted.
			const QRgb far = wide.pixel(2 * cw - 1, ch / 2);
			CHECK(qBlue(far) > 150 && qRed(far) < 100,
			      "a wide cluster's background covers both of its cells");
		}
		{
			// A REVERSE cell through the rasteriser, which nothing had sent
			// it either: branch coverage said `if (c.attrs & Attr::Reverse)`
			// had never been true here. Reverse is how a terminal shows a
			// SELECTION, so on the tiers that go through pixels -- sixel and
			// iTerm2, and the half-block fallback built on the same
			// rasteriser -- selected text was drawn by a path nothing had
			// ever exercised.
			//
			// Two things have to happen and the second is the one that is
			// easy to lose: the colours swap, AND the background is filled
			// even though it equals the default, because after the swap the
			// "background" is the foreground colour. Without the fill the
			// cell keeps the default ground and only the glyph changes, so a
			// selection looks like ordinary text in a slightly wrong colour.
			CellBuffer rv(4, 1);
			rv.put_cluster(0, 0, QStringLiteral("A"));
			rv.at(0, 0).attrs = Attr::Reverse;
			const QImage img = rasterize(rv, QGuiApplication::font(),
			                             TerminalGround::unanswered());
			// The corner of the cell, which the glyph does not reach: it is
			// the GROUND that reverse changes, and sampling the middle would
			// be sampling the letter.
			const QRgb ground = img.pixel(cw - 1, 0);
			const QRgb plain  = img.pixel(3 * cw - 1, 0);
			printf("info: reverse cell ground %06x, an ordinary one %06x\n",
			       unsigned(ground & 0xffffff), unsigned(plain & 0xffffff));
			CHECK(ground != plain,
			      "a reverse cell is rasterised on a different ground from "
			      "an ordinary one, which is what makes a selection visible "
			      "on the pixel tiers");
			// And specifically the default FOREGROUND, which is what the
			// swap produces. Asserting only "different" would pass against a
			// fill in any colour at all.
			CHECK(qRed(ground) > 180 && qGreen(ground) > 180
			      && qBlue(ground) > 180,
			      "and the ground it gets is the foreground colour the swap "
			      "moved there, not merely some other colour");
		}
		{
			// STRIKE through the rasteriser. It was the one
			// QFont-expressible attribute this path did not map: Bold,
			// Italic and Underline were all here, so a struck heading kept
			// its line on a terminal with no graphics and lost it on one
			// with pictures.
			//
			// Counted rather than sampled at a coordinate, because where
			// the line falls is the FONT's business -- a fixture that
			// probed one row would be asserting on metrics rather than on
			// the attribute.
			auto ink = [&](Attrs a) {
				CellBuffer one(2, 1);
				one.text(0, 0, QStringLiteral("x"), Color(), Color(), a);
				const QImage img = rasterize(one, QGuiApplication::font(),
				                             TerminalGround::unanswered());
				int n = 0;
				for (int y = 0; y < img.height(); ++y)
					for (int x = 0; x < img.width(); ++x)
						if (qRed(img.pixel(x, y)) > 120) ++n;
				return n;
			};
			const int plain = ink(Attrs());
			const int struck = ink(Attrs(Attr::Strike));
			printf("info: a plain cell inks %d pixel(s), a struck one %d\n",
			       plain, struck);
			CHECK(struck > plain,
			      "a struck cell is rasterised with its line, so a terminal "
			      "with pictures shows what one without already showed");
		}
		{
			// DIM through the rasteriser, which had no row for it at all.
			// Bold, Italic, Underline and Strike are all QFont switches and
			// are all thrown above; Dim is not a font property, so it was
			// dropped here while sgr_sequence() went on emitting SGR 2 --
			// and the tiers that go through these pixels are the ones that
			// CANNOT fall back to the terminal's own faint. A disabled
			// widget therefore rendered identically to a live one on sixel,
			// iTerm2 and kitty, which is every disabled widget in every
			// application, since cell_geometry.h sets Dim wherever
			// State_Enabled is absent.
			//
			// Measured on TWO grounds, and that is the point of the block
			// rather than thoroughness. Dim is a colour effect, so the
			// obvious implementation -- scale the foreground toward black --
			// is defined against black instead of against the ground, and
			// means opposite things in the two schemes: faint on a dark
			// terminal, and DARKER THAN ORDINARY TEXT on a light one, which
			// is the attribute rendered backwards. A one-ground fixture
			// passes that implementation, and half of terminals are each.
			//
			// The numbers below are luminance separations from the cell's
			// own ground, computed with the library's own weights so that
			// what is asserted is what has_minimum_contrast() decides on
			// rather than a second opinion about brightness.
			auto lum = [](QRgb c) {
				return (qRed(c) * 299 + qGreen(c) * 587 + qBlue(c) * 114) / 1000;
			};
			auto cell_image = [&](QRgb fg, QRgb bg, Attrs a) {
				CellBuffer one(2, 1);
				one.text(0, 0, QStringLiteral("M"), Color::rgb(fg),
				         Color::rgb(bg), a);
				return rasterize(one, QGuiApplication::font(),
				                 TerminalGround::unanswered());
			};
			// The FURTHEST any pixel in the cell gets from its ground: the
			// ink at the glyph's core, which is the thing a reader has to
			// tell from the background. Sampling a coordinate would be
			// asserting on where the font puts the stem of an M.
			auto separation = [&](const QImage &img, QRgb bg) {
				int worst = 0;
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
						worst = qMax(worst,
						             qAbs(lum(img.pixel(x, y)) - lum(bg)));
				return worst;
			};
			auto changed = [&](const QImage &a, const QImage &b) {
				int n = 0;
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
						if (a.pixel(x, y) != b.pixel(x, y)) ++n;
				return n;
			};
			auto inked = [&](const QImage &img, QRgb bg) {
				int n = 0;
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x)
						if (qAbs(lum(img.pixel(x, y)) - lum(bg)) > 8) ++n;
				return n;
			};

			// This path's own defaults on one side, and a real light scheme
			// on the other rather than the same pair swapped -- a swap would
			// share every channel value and could agree with a toward-black
			// implementation by arithmetic accident.
			const QRgb dark_bg = qRgb(16, 20, 24), dark_fg = qRgb(215, 218, 220);
			const QRgb light_bg = qRgb(255, 255, 255), light_fg = qRgb(32, 32, 32);
			const int floor_delta = 48;      // has_minimum_contrast()'s default

			const QImage dark_plain = cell_image(dark_fg, dark_bg, Attrs());
			const QImage dark_dim   = cell_image(dark_fg, dark_bg, Attrs(Attr::Dim));
			const QImage light_plain = cell_image(light_fg, light_bg, Attrs());
			const QImage light_dim   = cell_image(light_fg, light_bg, Attrs(Attr::Dim));
			const int dark_sep_plain = separation(dark_plain, dark_bg);
			const int dark_sep_dim   = separation(dark_dim, dark_bg);
			const int light_sep_plain = separation(light_plain, light_bg);
			const int light_sep_dim   = separation(light_dim, light_bg);
			printf("info: dim on a dark ground: %d pixel(s) differ, separation"
			       " %d plain and %d dim\n",
			       changed(dark_plain, dark_dim), dark_sep_plain, dark_sep_dim);
			printf("info: dim on a light ground: %d pixel(s) differ, separation"
			       " %d plain and %d dim\n",
			       changed(light_plain, light_dim), light_sep_plain, light_sep_dim);

			CHECK(changed(dark_plain, dark_dim) > 0,
			      "a dim cell is rasterised to different pixels from a plain "
			      "one, so the pixel tiers show what the text tier already "
			      "showed");
			// Both directions on each ground, because each alone passes
			// something wrong: "fainter" alone is satisfied by text dimmed
			// into invisibility, and "still legible" alone is satisfied by
			// not dimming at all.
			CHECK(dark_sep_dim < dark_sep_plain && dark_sep_dim >= floor_delta,
			      "and on a dark ground it is fainter than plain text while "
			      "still clearing the contrast floor the library enforces");
			CHECK(light_sep_dim < light_sep_plain && light_sep_dim >= floor_delta,
			      "and on a light ground too, where dimming toward black "
			      "would make it darker than plain text rather than fainter");

			// BOLD AND DIM TOGETHER. ECMA-48 gives them one cancelling code
			// between them -- SGR 22, "normal intensity" -- so they are two
			// ends of one property, and sgr_sequence() emits both when a
			// cell carries both. Matching that here means the weight comes
			// from the font and the faintness from the pen, and neither eats
			// the other. Asserted as a pair of relationships rather than as
			// pixel counts: heavier than dim alone, fainter than bold alone.
			const Attrs bold = Attr::Bold, bold_dim = Attr::Bold | Attr::Dim;
			const QImage dark_bold     = cell_image(dark_fg, dark_bg, bold);
			const QImage dark_bold_dim = cell_image(dark_fg, dark_bg, bold_dim);
			const int ink_dim      = inked(dark_dim, dark_bg);
			const int ink_bold_dim = inked(dark_bold_dim, dark_bg);
			const int sep_bold     = separation(dark_bold, dark_bg);
			const int sep_bold_dim = separation(dark_bold_dim, dark_bg);
			printf("info: bold+dim inks %d pixel(s) against dim's %d, and its"
			       " separation is %d against bold's %d\n",
			       ink_bold_dim, ink_dim, sep_bold_dim, sep_bold);
			CHECK(ink_bold_dim > ink_dim && sep_bold_dim < sep_bold,
			      "bold and dim together are heavier than dim alone and "
			      "fainter than bold alone, which is the pair not cancelling");

			// THE CLAMP, which is the half a default-coloured fixture
			// cannot reach. Halving the distance to the ground is safe on
			// the pairs this path ships with and cannot be safe on every
			// theme: a pair that starts near the contrast floor has no half
			// to give. So the fraction is a ceiling and has_minimum_contrast
			// decides the rest, and this is the pair that makes the two
			// disagree -- 70 apart, where half is 35 and the floor is 48.
			//
			// Asserted in both directions again. "Clears the floor" alone is
			// satisfied by not dimming at all, which is the failure this
			// whole entry is about, so the check also has to see it move.
			const QRgb near_fg = qRgb(150, 150, 150), near_bg = qRgb(80, 80, 80);
			const QImage near_plain = cell_image(near_fg, near_bg, Attrs());
			const QImage near_dim   = cell_image(near_fg, near_bg, Attrs(Attr::Dim));
			const int near_sep_plain = separation(near_plain, near_bg);
			const int near_sep_dim   = separation(near_dim, near_bg);
			printf("info: a pair %d apart dims to %d, floor %d\n",
			       near_sep_plain, near_sep_dim, floor_delta);
			CHECK(near_sep_dim >= floor_delta && near_sep_dim < near_sep_plain,
			      "a pair too close together to halve is dimmed only as far "
			      "as the contrast floor allows, rather than through it");

			// And the end of that walk, pinned as the limit it is: a pair
			// that was ALREADY below the floor gets no dimming at all. The
			// contrast fault is the theme's and dimming would compound it,
			// so the worst this path can do to a cell is leave it alone.
			// Recorded rather than left to be discovered, because a check
			// whose limits are unwritten gets quoted for guarantees it never
			// made.
			const QRgb flat_fg = qRgb(100, 100, 100), flat_bg = qRgb(80, 80, 80);
			const QImage flat_plain = cell_image(flat_fg, flat_bg, Attrs());
			const QImage flat_dim   = cell_image(flat_fg, flat_bg, Attrs(Attr::Dim));
			printf("info: a pair %d apart, under the floor already, changes"
			       " %d pixel(s) when dimmed\n",
			       separation(flat_plain, flat_bg), changed(flat_plain, flat_dim));
			CHECK(changed(flat_plain, flat_dim) == 0,
			      "and a pair already under the floor is not dimmed at all, "
			      "since dimming an illegible cell only compounds a fault "
			      "that is the theme's");

			// The CONTROL, and it is about confinement rather than about
			// dim: a cell carrying no attribute must be untouched by any of
			// this. Its strongest ink is the foreground it was given,
			// exactly -- not a colour a fraction of the way toward the
			// ground -- so a dimming rule that leaked into the plain path
			// would show up here as a separation short of the full one.
			printf("info: a plain cell's separation is %d dark and %d light,"
			       " the declared pairs are %d and %d apart\n",
			       dark_sep_plain, light_sep_plain,
			       qAbs(lum(dark_fg) - lum(dark_bg)),
			       qAbs(lum(light_fg) - lum(light_bg)));
			CHECK(dark_sep_plain == qAbs(lum(dark_fg) - lum(dark_bg))
			      && light_sep_plain == qAbs(lum(light_fg) - lum(light_bg)),
			      "a cell with no attributes reaches its declared foreground "
			      "exactly, on both grounds, so the dimming is confined to "
			      "the attribute it is about");
		}
		{
			// COLOR::INDEXED THROUGH THE RASTERISER, which collapsed it
			// into the default. `Color` has exactly three kinds --
			// Default, Indexed and Rgb -- and the two lines that resolve a
			// cell's colours here asked only whether the kind was Rgb, so
			// an Indexed cell took the same branch as a cell that had
			// stated no colour at all. The text tier does not:
			// append_color() writes ESC[38;5;<n>m and the terminal paints
			// the index itself, so one frame said two different things
			// depending on which tier carried it -- the same shape as
			// 8.244's Dim and 8.250's ground. section 8.255.
			//
			// An APPLICATION is what meets this, which is why the fixtures
			// below build the cells by hand rather than driving a widget:
			// Color::indexed() is a public constexpr constructor and
			// CellTheme's fields are public, while nothing in src/ writes
			// an Indexed colour into a cell. quantise() is the only
			// producer and its output is consumed inside sgr_sequence()
			// and contrast_violations() without being written back.
			//
			// Asserted against xterm256_rgb() rather than against a triple
			// typed here: that function is the library's own answer for
			// what an index stands for, it is what the sixel encoder
			// already emits and what Color::luminance() already measures,
			// and a second table written into a check is the
			// parallel-copy hazard code-style.md names.
			//
			// The two indices are chosen in the 6x6x6 cube (16 and above)
			// so that they mean the same thing on every terminal: 0..15
			// are the user's own scheme and are pinned separately below.
			// 196 is the cube's pure red and 226 its pure yellow, and
			// neither is mistakable for this path's defaults -- #d7dadc
			// ink on a #101418 ground.
			const int fg_index = 196, bg_index = 226;
			const QRgb want_fg = xterm256_rgb(fg_index) & 0xffffffu;
			const QRgb want_bg = xterm256_rgb(bg_index) & 0xffffffu;

			auto raster = [&](Color fg, Color bg, const TerminalGround &g) {
				CellBuffer one(2, 1);
				one.text(0, 0, QStringLiteral("M"), fg, bg);
				// CELL ZERO ONLY, and cropping is not tidiness. The
				// buffer is two wide so the glyph has a neighbour it
				// must not bleed into, and cell one states no colour at
				// all -- so it moves with the GROUND, which is the very
				// thing two of the comparisons below assert does not
				// happen to a cell that states its own.
				return rasterize(one, QGuiApplication::font(), g)
				           .copy(0, 0, cw, ch);
			};
			// The far corner of the cell, which no glyph reaches: the
			// background fill is exact where the ink is antialiased, and
			// the bottom right is the corner an M is furthest from. The
			// Reverse check above samples a corner for the same reason.
			auto corner = [&](const QImage &img) {
				return QRgb(img.pixel(cw - 1, ch - 1) & 0xffffffu);
			};
			// The pixel FURTHEST from the cell's ground, which is the ink
			// at the glyph's core. Sampling a coordinate would be
			// asserting on where the font puts the stem of an M; asking
			// for the extreme finds the ink wherever the metrics put it,
			// and at the core the glyph is fully covered, so the value
			// there is the pen's exactly rather than a blend.
			auto ink = [&](const QImage &img, QRgb ground) {
				QRgb best = ground; int worst = -1;
				for (int y = 0; y < ch; ++y)
					for (int x = 0; x < cw; ++x) {
						const QRgb p = QRgb(img.pixel(x, y) & 0xffffffu);
						const int d = qAbs(qRed(p) - qRed(ground))
						            + qAbs(qGreen(p) - qGreen(ground))
						            + qAbs(qBlue(p) - qBlue(ground));
						if (d > worst) { worst = d; best = p; }
					}
				return best;
			};

			const TerminalGround silent = TerminalGround::unanswered();
			const QRgb own_bg = qRgb(16, 20, 24) & 0xffffffu;

			const QImage idx_fg = raster(Color::indexed(fg_index), Color(), silent);
			const QImage rgb_fg = raster(Color::rgb(xterm256_rgb(fg_index)),
			                             Color(), silent);
			const QImage def_fg = raster(Color(), Color(), silent);
			printf("info: an indexed foreground inks %06x, the same colour"
			       " stated as RGB inks %06x, a default cell inks %06x, and"
			       " index %d is %06x\n",
			       unsigned(ink(idx_fg, own_bg)), unsigned(ink(rgb_fg, own_bg)),
			       unsigned(ink(def_fg, own_bg)), fg_index, unsigned(want_fg));
			// Both halves, because each alone passes something wrong.
			// "reaches the index's colour" alone would be satisfied by a
			// rasteriser that had started painting everything red, and
			// "differs from the default" alone by one that had picked any
			// other colour at all -- including the cube entry next door.
			CHECK(ink(idx_fg, own_bg) == want_fg && ink(def_fg, own_bg) != want_fg,
			      "an indexed foreground rasterises to the colour that index"
			      " stands for, not to the terminal's default ink");
			// And the whole image, not one pixel of it: an indexed colour
			// and the RGB it stands for are the same colour, so the two
			// frames must be indistinguishable. This is the assertion that
			// cannot be satisfied by a coincidence at one coordinate.
			CHECK(!idx_fg.isNull() && idx_fg == rgb_fg && idx_fg != def_fg,
			      "and is indistinguishable from the same colour stated as"
			      " RGB, pixel for pixel");

			const QImage idx_bg = raster(Color(), Color::indexed(bg_index), silent);
			const QImage rgb_bg = raster(Color(),
			                             Color::rgb(xterm256_rgb(bg_index)),
			                             silent);
			const QImage def_bg = raster(Color(), Color(), silent);
			printf("info: an indexed background fills %06x, the same colour"
			       " stated as RGB fills %06x, a default cell fills %06x,"
			       " and index %d is %06x\n",
			       unsigned(corner(idx_bg)), unsigned(corner(rgb_bg)),
			       unsigned(corner(def_bg)), bg_index, unsigned(want_bg));
			// The background carries a second failure the foreground does
			// not, and it is why the corner is sampled rather than the
			// ink: the fill is skipped entirely when bg equals the
			// default, so an unresolved Indexed background did not merely
			// paint the wrong colour, it painted nothing and left the
			// region fill showing through.
			CHECK(corner(idx_bg) == want_bg && corner(def_bg) != want_bg,
			      "an indexed background rasterises to the colour that index"
			      " stands for, not to the terminal's default ground");
			CHECK(!idx_bg.isNull() && idx_bg == rgb_bg && idx_bg != def_bg,
			      "and it too is indistinguishable from the same colour"
			      " stated as RGB");

			// ---- the low sixteen, and the decision about them ----
			//
			// xterm256_rgb() covers all 256, and 0..15 are not a formula:
			// they are the user's own scheme, which this tree asks the
			// terminal for with OSC 4 and keeps in the global that
			// set_terminal_palette() writes. That global is why nothing
			// had to be plumbed in here -- xterm256_rgb() already consults
			// it through low16(), so calling it IS asking the terminal,
			// and a second route from caps_.palette16 into this file would
			// be a second copy of one choice.
			//
			// Using it is the answer rather than merely the reachable one.
			// The whole defect is two tiers disagreeing about one frame:
			// on the text tier Color::indexed(1) goes out as an SGR index
			// and the terminal paints the red the USER chose, so painting
			// the xterm table's red into the pixels would not close the
			// disagreement, it would move it. Where the terminal has not
			// said, the xterm table is the only RGB there is -- the hand
			// table in Color::luminance() is a luminance and not a colour
			// -- and it is what every other consumer here already assumes.
			//
			// Pinned in both directions so the decision cannot be quietly
			// reversed: with a scheme reported, the scheme's colour; with
			// none, the xterm table's.
			{
				const QVector<QRgb> had = terminal_palette();
				QVector<QRgb> scheme(16);
				// Deliberately nothing like the xterm defaults, so that a
				// rasteriser ignoring the report cannot pass by accident:
				// index 1 here is a bright cyan-green where xterm's is the
				// dark red 0x800000.
				for (int i = 0; i < 16; ++i)
					scheme[i] = qRgb(7 * i, 248 - 8 * i, 128 + 4 * i);
				set_terminal_palette(scheme);
				const QRgb reported = xterm256_rgb(1) & 0xffffffu;
				const QImage with_scheme =
				    raster(Color::indexed(1), Color(), silent);
				set_terminal_palette(QVector<QRgb>());
				const QRgb unasked = xterm256_rgb(1) & 0xffffffu;
				const QImage without =
				    raster(Color::indexed(1), Color(), silent);
				set_terminal_palette(had);        // global: put it back
				printf("info: index 1 rasterises to %06x with the terminal's"
				       " scheme reported (%06x) and %06x with it unasked"
				       " (%06x)\n",
				       unsigned(ink(with_scheme, own_bg)), unsigned(reported),
				       unsigned(ink(without, own_bg)), unsigned(unasked));
				CHECK(reported == (scheme[1] & 0xffffffu)
				      && ink(with_scheme, own_bg) == reported,
				      "an index below sixteen rasterises to the colour the"
				      " terminal reported for it, so the pixel tiers paint"
				      " the palette the user configured");
				CHECK(unasked != reported && ink(without, own_bg) == unasked,
				      "and to the xterm table's when the terminal was never"
				      " asked, which is what every other consumer of an"
				      " index here already assumes");
			}

			// ---- the two controls, which must NOT move ----
			//
			// 8.250 gave these functions a TerminalGround and two rules
			// about it: composite_under takes the background alone, while
			// default_bg and default_fg abstain together, because a real
			// background under a guessed foreground is the one combination
			// that can come out unreadable. Resolving Indexed is a
			// different question and must not touch either rule -- an
			// indexed colour is a colour the CELL states, so no fallback
			// is consulted for it at all, and which fallback a
			// Color::Default cell gets is exactly as it was.
			//
			// Neither of these goes red against the unfixed tree, which is
			// what they are for and is why both are proved by sabotage
			// instead.
			TerminalGround answered;
			answered.default_bg = qRgb(255, 255, 255);
			answered.default_fg = qRgb(0, 0, 0);
			const QImage def_answered = raster(Color(), Color(), answered);
			printf("info: a Color::Default cell fills %06x on an answered"
			       " ground and %06x on a silent one, inking %06x and %06x\n",
			       unsigned(corner(def_answered)), unsigned(corner(def_bg)),
			       unsigned(ink(def_answered, qRgb(255, 255, 255) & 0xffffffu)),
			       unsigned(ink(def_bg, own_bg)));
			CHECK(corner(def_answered) == (qRgb(255, 255, 255) & 0xffffffu)
			      && ink(def_answered, qRgb(255, 255, 255) & 0xffffffu)
			         == (qRgb(0, 0, 0) & 0xffffffu)
			      && corner(def_bg) == own_bg,
			      "a Color::Default cell still takes the ground it is given,"
			      " both colours of it, which is 8.250's rule untouched");
			// And a Color::Rgb cell is what it says it is whatever the
			// ground -- the branch that was already right, asserted so
			// that a resolver which had started consulting the ground for
			// every kind would be caught rather than merely suspected.
			const QRgb states_fg = qRgb(12, 200, 34), states_bg = qRgb(90, 5, 180);
			const QImage rgb_answered = raster(Color::rgb(states_fg),
			                                   Color::rgb(states_bg), answered);
			const QImage rgb_silent = raster(Color::rgb(states_fg),
			                                 Color::rgb(states_bg), silent);
			printf("info: an RGB cell fills %06x/%06x and inks %06x/%06x on"
			       " the answered and silent grounds\n",
			       unsigned(corner(rgb_answered)), unsigned(corner(rgb_silent)),
			       unsigned(ink(rgb_answered, states_bg & 0xffffffu)),
			       unsigned(ink(rgb_silent, states_bg & 0xffffffu)));
			CHECK(rgb_answered == rgb_silent
			      && corner(rgb_silent) == (states_bg & 0xffffffu)
			      && ink(rgb_silent, states_bg & 0xffffffu)
			         == (states_fg & 0xffffffu),
			      "and a Color::Rgb cell is unchanged, reaching both colours"
			      " it states and reaching them on either ground");
		}
		bool red_seen = false;
		for (int y = 0; y < ch && !red_seen; ++y)
			for (int x = cw; x < 3 * cw; ++x) {
				QRgb p = px.pixel(x, y);
				if (qRed(p) > 150 && qGreen(p) < 100) { red_seen = true; break; }
			}
		CHECK(red_seen, "rasterizer draws coloured glyphs");
	}

	// ---- halfblock composite: opacity semantics (section 5.7) ----
	{
		CellBuffer frame(10, 4);
		frame.text(1, 1, QStringLiteral("KEEP"));
		// opaque left half, translucent right half
		QImage ov(10 * cw, 4 * ch, QImage::Format_ARGB32);
		ov.fill(Qt::transparent);
		QPainter p(&ov);
		p.fillRect(6 * cw, 0, 4 * cw, 4 * ch, QColor(255, 0, 0, 255));   // opaque
		p.fillRect(0, 0, 6 * cw, 4 * ch, QColor(0, 80, 255, 90));        // translucent
		p.end();
		compose_halfblocks(frame, ov, QRect(0, 0, 10, 4),
		                   TerminalGround::unanswered());
		CHECK(frame.at(1, 1).ch == QStringLiteral("K"),
		      "text under translucent overlay survives");
		CHECK(frame.at(1, 1).bg.kind() == Color::Rgb,
		      "translucent overlay tints the cell background");
		CHECK(frame.at(7, 1).ch == QStringLiteral("▀"),
		      "opaque overlay becomes half-block pixels");
		CHECK(frame.at(7, 1).fg.kind() == Color::Rgb
		      && qRed(frame.at(7, 1).fg.value()) > 200,
		      "half-block carries the overlay colour");
	}

	// ---- composited TWICE from one image, which is the cache's whole job ----
	//
	// 8.599 remembers the per-cell sampling, which is the largest single
	// cost this library measures: a full-screen overlay re-derived about 2.3
	// million pixel reads a frame from an image and a geometry that had not
	// moved. What makes that sound and nearly got it wrong is that THE
	// COMPOSER DOES NOT ASSIGN A WHOLE CELL. Three of its four tiers
	// deliberately leave a field, so a cache that replayed cells would
	// freeze what the tier meant to keep.
	//
	// Both halves are asserted by composing the SAME image over two frames
	// that differ only in the field the composer keeps -- which is a cache
	// hit by construction, the key being the image, the rect, the ground and
	// the extent. Against a composer with no cache at all they are simply
	// true; against the first version of one they are what went red.
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const TerminalGround ground = TerminalGround::unanswered();

		// A SCRIM KEEPS EACH FRAME'S OWN TEXT. The translucent tier tints
		// the background and leaves ch, fg, attrs and width alone, so the
		// text under a scrim is the frame's and never the cache's. This is
		// the common case and the expensive one: an Overlay at opacity < 1
		// over a window whose text is changing.
		QImage scrim(4 * cw, 2 * ch, QImage::Format_ARGB32);
		scrim.fill(QColor(0, 60, 200, 100));          // translucent tier
		auto under_scrim = [&](const QString &text) {
			CellBuffer frame(4, 2);
			frame.text(0, 0, text);
			compose_halfblocks(frame, scrim, QRect(0, 0, 4, 2), ground);
			return frame.at(1, 0);
		};
		const Cell first  = under_scrim(QStringLiteral("aaaa"));
		const Cell second = under_scrim(QStringLiteral("bbbb"));
		// The relationship, not either cell: the glyph must be each
		// frame's own and the tint must be the same, because the scrim
		// and what it blends over have not changed. One without the
		// other would also be true of a composer that ignored the
		// image, or of one that ignored the frame.
		CHECK(first.ch == QStringLiteral("a") && second.ch == QStringLiteral("b")
		      && first.bg == second.bg && first.bg.kind() == Color::Rgb,
		      "a scrim composited a second time tints the same ground and"
		      " keeps the text the second frame actually holds");

		// AN ICON KEEPS EACH FRAME'S OWN BACKGROUND. The half-covered
		// tier sets the glyph and leaves bg, so what shows through the
		// uncovered half is the frame's background -- and a cell replayed
		// whole would show the first frame's.
		QImage icon(4 * cw, 2 * ch, QImage::Format_ARGB32);
		icon.fill(Qt::transparent);
		{
			QPainter q(&icon);
			q.fillRect(0, 0, 4 * cw, ch / 2, QColor(255, 255, 0, 255));
			q.end();
		}
		auto under_icon = [&](QRgb pane) {
			CellBuffer frame(4, 2);
			for (int y = 0; y < 2; ++y)
				for (int x = 0; x < 4; ++x) frame.at(x, y).bg = Color::rgb(pane);
			compose_halfblocks(frame, icon, QRect(0, 0, 4, 2), ground);
			return frame.at(1, 0);
		};
		const Cell on_red  = under_icon(qRgb(180, 0, 0));
		const Cell on_blue = under_icon(qRgb(0, 0, 180));
		CHECK(on_red.ch == on_blue.ch && on_red.ch == QStringLiteral("▀")
		      && on_red.bg == Color::rgb(qRgb(180, 0, 0))
		      && on_blue.bg == Color::rgb(qRgb(0, 0, 180)),
		      "an icon composited a second time draws the same half-block and"
		      " keeps the pane colour the second frame actually holds");
	}

	// ---- an indexed cell background, under a translucent overlay ----
	//
	// The third site that collapsed Color::Indexed into a default, and it
	// is not in the rasteriser: compose_halfblocks()' translucent branch
	// asks what is BEHIND the cell so it can blend the overlay pixel over
	// it, and it asked the same `kind() == Color::Rgb` question. A cell
	// whose theme named an indexed background was therefore tinted as
	// though the terminal's own ground were behind it, so a translucent
	// popup over a coloured pane came out the colour of a popup over an
	// empty screen. section 8.255.
	//
	// Note which fallback this site takes when the cell states nothing:
	// `composite_under`, not `default_bg`. That is 8.250's split and it is
	// untouched here -- compositing alpha is a one-colour question, so the
	// background alone answers it, while a Color::Default CELL needs the
	// pair and abstains. Resolving Indexed is a third thing again: the
	// cell said what colour it is, so no fallback is consulted at all.
	{
		QImage tint(4 * cw, 2 * ch, QImage::Format_ARGB32);
		tint.fill(QColor(200, 0, 0, 120));           // translucent: the tint branch

		const int index = 226;                       // the cube's pure yellow
		auto composited = [&](Color under) {
			CellBuffer frame(4, 2);
			for (int y = 0; y < 2; ++y)
				for (int x = 0; x < 4; ++x) frame.at(x, y).bg = under;
			compose_halfblocks(frame, tint, QRect(0, 0, 4, 2),
			                   TerminalGround::unanswered());
			const Cell &c = frame.at(1, 1);
			return c.bg.kind() == Color::Rgb ? QRgb(c.bg.value() & 0xffffffu)
			                                 : QRgb(0xffffffffu);
		};
		const QRgb over_index = composited(Color::indexed(index));
		const QRgb over_rgb   = composited(Color::rgb(xterm256_rgb(index)));
		const QRgb over_none  = composited(Color());
		printf("info: a translucent overlay over an indexed background"
		       " composites to %06x, over the same colour stated as RGB to"
		       " %06x, and over a stated-nothing cell to %06x\n",
		       unsigned(over_index), unsigned(over_rgb), unsigned(over_none));
		// The relationship rather than the blend: recomputing the
		// arithmetic here would be the check agreeing with the code it is
		// checking. An index and the RGB it stands for are one colour, so
		// the two composites must be one value -- and the pair with the
		// third assertion says it is not merely that everything landed on
		// the ground.
		CHECK(over_index == over_rgb && over_index != over_none,
		      "a translucent overlay over an indexed cell background is"
		      " composited over the colour that index stands for, not over"
		      " the terminal's own ground");
	}

	// ---- rasterising only what changed gives the same picture ----
	// The relationship, not either image: a frame rendered wholly, and the
	// previous frame's image brought up to date over the changed cells, must
	// be pixel-for-pixel the same. That is what lets the frame loop keep one
	// image and repaint a corner of it, which is the only thing that would
	// bring the software-composite path inside section 11 -- rasterising
	// 200x60 measures 18.4 ms against a 16 ms budget.
	{
		CellBuffer a(12, 4), b(12, 4);
		a.text(0, 0, QStringLiteral("hello there"));
		a.text(0, 1, QStringLiteral("second row.."));
		a.text(0, 2, QStringLiteral("third row..."));
		b = a;
		b.text(3, 1, QStringLiteral("XY"));           // the only difference
		const QRect changed(3, 1, 2, 1);

		const QFont font = QGuiApplication::font();
		const QImage whole_b = rasterize(b, font, TerminalGround::unanswered());
		QImage incremental = rasterize(a, font, TerminalGround::unanswered());
		rasterize_into(incremental, b, font, changed,
		               TerminalGround::unanswered());
		CHECK(!whole_b.isNull() && incremental == whole_b,
		      "a frame repainted over its changed cells equals one rendered"
		      " whole");

		// The pair, and it is not decoration: an implementation that ignored
		// the rectangle and repainted everything would satisfy the line above
		// perfectly while saving nothing. Given a region that does NOT cover
		// the change, the result must still differ.
		QImage missed = rasterize(a, font, TerminalGround::unanswered());
		rasterize_into(missed, b, font, QRect(8, 3, 2, 1),
		               TerminalGround::unanswered());
		CHECK(missed != whole_b,
		      "and a region that misses the change does not, so the rectangle"
		      " is obeyed");
	}

	// ---- the tiles a damage region touches ----
	// The kitty path cannot place a patch wherever the damage happens to
	// fall: replacing a placement vacates its old rectangle, measured at 0
	// pixels of the first image, so a patch that moves erases the last one.
	// A fixed tile grid makes the rectangle repeat, which is what lets an id
	// be reused, which is what bounds the placement count by the tile count
	// rather than by frames.
	{
		const QSize grid(20, 12);
		// One cell, and the tile it falls in -- not the cell.
		const QVector<QRect> one = dirty_tiles(QRegion(QRect(5, 3, 1, 1)), grid, 4);
		CHECK(one.size() == 1 && one[0] == QRect(4, 0, 4, 4),
		      "a one-cell damage dirties the tile it lands in");

		// Across a boundary: two tiles, and the pair is the point -- a
		// quantiser that returned one tile would lose half the damage, and
		// one that returned every tile would cost the screen.
		const QVector<QRect> pair = dirty_tiles(QRegion(QRect(3, 1, 2, 1)), grid, 4);
		CHECK(pair.size() == 2, "damage across a boundary dirties both tiles");

		// The union COVERS the damage, which is the property the picture
		// depends on, asserted rather than inferred from the counts above.
		QRegion covered;
		for (const QRect &t : pair) covered += t;
		CHECK(covers(covered, QRect(3, 1, 2, 1)),
		      "and the tiles it returns cover the damage");

		// Clipped at the edge: a 20x12 grid in tiles of 8 has a 4-wide
		// column and a 4-tall row left over, and a tile running off the
		// screen would place pixels nobody can see.
		const QVector<QRect> edge = dirty_tiles(QRegion(QRect(19, 11, 1, 1)), grid, 8);
		CHECK(edge.size() == 1 && edge[0] == QRect(16, 8, 4, 4),
		      "and a tile at the edge is clipped to the screen");

		CHECK(dirty_tiles(QRegion(), grid, 4).isEmpty()
		      && dirty_tiles(QRegion(QRect(0, 0, 4, 4)), grid, 0).isEmpty(),
		      "no damage and no tile size are both nothing to redraw");
	}

	// ---- the rasteriser says what it painted ----
	// It widens the rectangle leftwards to the start of a wide cluster,
	// because a continuation cell carries no glyph and a region beginning
	// there would paint nothing. The frame loop clips its placement and
	// overlay painter to the SAME rectangle -- clip to the narrower one and
	// that column gets fresh cell pixels with no overlay drawn back over
	// them, a hole one cell wide. Returning the rectangle is what keeps the
	// expansion rule in one place instead of two.
	{
		CellBuffer wide(8, 2);
		wide.text(0, 0, QStringLiteral("ab"));
		wide.put_cluster(2, 0, QString(QChar(0x6f22)));   // two columns
		wide.text(4, 0, QStringLiteral("cd"));
		const QFont font = QGuiApplication::font();
		QImage img = rasterize(wide, font, TerminalGround::unanswered());

		// Asked for the continuation cell alone; must report the cluster's
		// start. Paired with a request that needs no widening, because
		// "returns something starting at 2" is also true of a function that
		// always returns the whole frame.
		const QRect got = rasterize_into(img, wide, font, QRect(3, 0, 1, 1),
		                                 TerminalGround::unanswered());
		const QRect plain = rasterize_into(img, wide, font, QRect(5, 0, 1, 1),
		                                   TerminalGround::unanswered());
		CHECK(got.left() == 2 && plain.left() == 5,
		      "the rasteriser widens to a wide cluster's start and says so,"
		      " and does not widen what needs no widening");
	}

	// ---- what the PIXEL path must repaint ----
	// The cell diff is NOT the damage for a rasterised frame: an overlay
	// that MOVES changes pixels under cells that did not change, so a region
	// computed from the diff alone leaves the overlay's old position on
	// screen. Nothing else remembers where it was, which is why
	// FrameScheduler keeps prev_overlays_ beside prev_.
	//
	// Tested as a pure function rather than through the frame loop: the
	// union is the part that can be wrong, and the wiring is one call.
	{
		const QRegion diff(QRect(2, 2, 1, 1));
		const QVector<QRect> was { QRect(10, 10, 4, 2) };
		const QVector<QRect> now { QRect(20, 20, 4, 2) };

		const QRegion moved = FrameScheduler::pixel_damage(diff, was, now);
		// Both positions, and the cell that changed. The OLD one is the
		// half a diff-only region misses, and it is the half that leaves a
		// ghost of the overlay behind.
		CHECK(covers(moved, QRect(10, 10, 4, 2))
		      && covers(moved, QRect(20, 20, 4, 2))
		      && moved.contains(QPoint(2, 2)),
		      "a moved overlay damages where it was as well as where it is");
		// And it does not swallow the screen: a union that returned
		// everything would satisfy the line above and cost the whole frame.
		CHECK(!moved.contains(QPoint(60, 40)),
		      "and nothing it did not touch");

		const QRegion still = FrameScheduler::pixel_damage(diff, was, was);
		CHECK(covers(still, QRect(10, 10, 4, 2)) && still.contains(QPoint(2, 2)),
		      "an overlay that stayed put is still repainted, being composited"
		      " over cells that changed under it");
		CHECK(FrameScheduler::pixel_damage(QRegion(), {}, {}).isEmpty(),
		      "and no cells and no overlays is nothing to repaint");
	}

	// ---- Overlay API + registry ----
	{
		// The overlay's GUI twin is a top-level widget placed against the
		// first visible top-level it can find (section 5.7), so with no window
		// open at all it keeps Qt's default 640x480 -- which is off the grid,
		// and what GridGuard reported here. An application always has a window
		// by the time it shows an overlay, so the test has one too, sized in
		// cells like every other window in the suite. Its cell rect then
		// resolves against a grid-aligned origin.
		QWidget base;
		base.setAttribute(Qt::WA_DontShowOnScreen);
		base.resize(GridMetrics::cells(20, 6));
		base.show();
		QCoreApplication::processEvents();

		CHECK(Overlay::visible_overlays().isEmpty(), "registry starts empty");
		Overlay o;
		QImage img(4 * cw, 2 * ch, QImage::Format_ARGB32);
		img.fill(QColor(255, 255, 0, 200));
		o.set_image(img);
		o.set_rect(QRectF(2, 1, 4, 2));
		CHECK(Overlay::visible_overlays().isEmpty(), "hidden overlay not listed");
		o.show();
		CHECK(Overlay::visible_overlays().size() == 1, "shown overlay listed");
		o.set_opacity(0.5);
		const QImage half = o.image();
		CHECK(qAlpha(half.pixel(1, 1)) < 130, "opacity multiplies into alpha");
		CHECK(o.opacity() == 0.5,
		      "and the overlay reports the opacity it was given, which "
		      "image() cannot answer because it has applied it");
		// The clamp, which nothing could observe until there was a reader:
		// a value outside 0..1 is a caller's arithmetic having gone wrong,
		// and an unclamped one reaches an alpha byte that wraps.
		o.set_opacity(2.5);
		const qreal high = o.opacity();
		o.set_opacity(-1.0);
		CHECK(high == 1.0 && o.opacity() == 0.0,
		      "and an opacity outside the range is clamped rather than "
		      "wrapped around the alpha byte");
		// AND A SECOND OPACITY IS APPLIED, not the first one remembered.
		// image() caches the faded copy since 8.598 -- it was converting the
		// format and repainting the whole image on every call, about 0.75 ms
		// of every frame carrying a translucent full-screen overlay -- and a
		// cache keyed without the opacity would answer the first call
		// correctly and every later one with a stale picture. The check above
		// reads image() once and cannot see that; this reads it twice at two
		// opacities and compares, which is the one question a cache can get
		// wrong here.
		o.set_opacity(0.9);
		const int faint = qAlpha(o.image().pixel(1, 1));
		o.set_opacity(0.1);
		const int strong = qAlpha(o.image().pixel(1, 1));
		printf("info: alpha at opacity 0.9 is %d and at 0.1 is %d\n",
		       faint, strong);
		CHECK(faint > strong,
		      "and a second opacity is applied rather than the first one"
		      " remembered, which is what a cache keyed without it would do");

		o.set_opacity(0.5);                   // as the cases below expect
		Overlay o2;
		o2.set_image(img); o2.set_z(-1); o2.show();
		CHECK(Overlay::visible_overlays().first() == &o2, "overlays z-ordered");
		o.hide(); o2.hide();
		CHECK(Overlay::visible_overlays().isEmpty(), "hidden overlays leave registry");

		// EQUAL z KEEPS CREATION ORDER (8.623), which is what `cell.h`
		// already says equal z means for a placement -- "equal z keeps the
		// order the painter produced them in" -- and which visible_overlays()
		// did not guarantee: it used std::sort. That was invisible while the
		// only consumer was the compositor painting them bottom-to-top in one
		// pass, and matters now that the GUI twin restack raises real windows
		// in this order, where an unspecified order is a stack that can
		// reshuffle on any sync for no reason an application can see.
		//
		// TWENTY, and the number is measured rather than round. libstdc++
		// insertion-sorts below 16 elements, which IS stable, so std::sort
		// preserves creation order up to n=16 and reorders from n=17 -- so a
		// check with two or three overlays passes against the unstable
		// spelling and tests nothing. At twenty it fails against it.
		{
			// A plain array, so construction order IS index order and the
			// expectation needs no bookkeeping of its own.
			Overlay many[20];
			for (Overlay &o : many) {
				o.set_image(img);
				o.set_z(7);                   // all the same
				o.show();
			}
			const QVector<Overlay *> listed = Overlay::visible_overlays();
			bool in_order = listed.size() == 20;
			for (int i = 0; in_order && i < listed.size(); ++i)
				if (listed[i] != &many[i]) in_order = false;
			CHECK(in_order,
			      "twenty overlays at one z come back in the order they were"
			      " created, so the order the twins are raised in is settled"
			      " rather than whatever the sort happened to do");
			for (Overlay &o : many) o.hide();
		}
		CHECK(Overlay::visible_overlays().isEmpty(),
		      "and they leave the registry again");

		// DELETED while visible, which is a different question from hidden
		// and a worse one. The registry holds raw pointers and hands them to
		// the compositor, so an overlay that failed to remove itself would
		// be dereferenced after it was freed -- and the suite runs under
		// AddressSanitizer in one of the six configurations, which is what
		// makes this check load-bearing rather than decorative.
		//
		// It is also the only thing that heap-allocates one. Coverage put
		// the deleting destructor at zero, and an application writes
		// `new Overlay(this)` and lets Qt's parent ownership free it, which
		// is the arrangement nothing here had ever built.
		QObject owner;
		auto *heap = new Overlay(&owner);
		heap->set_image(img);
		heap->show();
		CHECK(Overlay::visible_overlays().size() == 1,
		      "an overlay owned by a parent registers like any other");
		delete heap;
		CHECK(Overlay::visible_overlays().isEmpty(),
		      "and deleting it takes it out of the registry, so the "
		      "compositor is never handed a pointer to freed memory");
	}


	// ---- viewport cropping (section 16.3) ------------------------------------
	//
	// The case section 16.3 measured and left open: a sticker scrolled so that
	// it is half out of view. Its cell_rect runs past the grid, and every pixel
	// tier placed it whole -- kitty and sixel drawing outside the terminal, and
	// a placement scrolled off the top positioned at a negative row. Only the
	// mosaic tier was safe, because it composites into the CellBuffer.
	{
		// 4 cells wide, 4 tall, at 10x19 per cell.
		QImage art(40, 76, QImage::Format_ARGB32);
		art.fill(qRgb(200, 40, 40));

		const QSize grid(20, 10);
		// Fully visible: nothing is cropped, and the source is the whole image.
		CroppedPlacement whole = crop_placement(QRect(2, 2, 4, 4), art.size(), grid);
		CHECK(whole.cells == QRect(2, 2, 4, 4) && whole.source == QRect(0, 0, 40, 76),
		      "a placement inside the grid is not cropped");

		// Off the bottom: rows 8 and 9 are visible, 10 and 11 are not.
		CroppedPlacement bottom = crop_placement(QRect(2, 8, 4, 4), art.size(), grid);
		CHECK(bottom.cells == QRect(2, 8, 4, 2),
		      "a placement past the bottom keeps only the visible rows");
		CHECK(bottom.source == QRect(0, 0, 40, 38),
		      "and takes the matching top half of the image");

		// Off the top, which is the scrolled case and the one that produced a
		// negative row before.
		CroppedPlacement top = crop_placement(QRect(2, -2, 4, 4), art.size(), grid);
		CHECK(top.cells == QRect(2, 0, 4, 2),
		      "a placement above the grid starts at row 0, never negative");
		CHECK(top.source == QRect(0, 38, 40, 38),
		      "and takes the matching bottom half of the image");

		// Off the right edge.
		CroppedPlacement right = crop_placement(QRect(18, 2, 4, 4), art.size(), grid);
		CHECK(right.cells == QRect(18, 2, 2, 4) && right.source == QRect(0, 0, 20, 76),
		      "a placement past the right edge keeps only the visible columns");

		// THE PRODUCER'S CLIP, which is the grid's own bound arriving by a
		// second route: a surface its ancestors clip is wholly inside the
		// terminal and partly outside its viewport, so no test above can
		// reach it. 8.502.
		//
		// The expected source rectangles are the same ones the grid cases
		// above produce for the same geometry, written out separately rather
		// than shared, so the two routes are asserted to agree rather than
		// assumed to.
		CroppedPlacement unclipped =
		    crop_placement(QRect(2, 2, 4, 4), art.size(), grid, false,
		                   QRect(2, 2, 1, 1));
		CHECK(unclipped.cells == QRect(2, 2, 4, 4)
		          && unclipped.source == QRect(0, 0, 40, 76),
		      "a placement with has_clip false restricts nothing, and the"
		      " rectangle beside the flag is not read");

		// Bottom two rows hidden by the clip rather than by the grid, at a
		// position where the grid crops nothing at all.
		CroppedPlacement held =
		    crop_placement(QRect(2, 2, 4, 4), art.size(), grid, true,
		                   QRect(2, 2, 4, 2));
		CHECK(held.cells == QRect(2, 2, 4, 2),
		      "a clip keeps only the cells it names, the grid having nothing"
		      " to say about them");
		CHECK(held.source == QRect(0, 0, 40, 38),
		      "and the source follows it, so a half-visible surface shows the"
		      " half that is visible rather than all of itself squeezed into"
		      " the cells that remain");

		// A clip above the placement, which is the scrolled-down case: the
		// viewport's cells are below the surface's own origin.
		CroppedPlacement lower =
		    crop_placement(QRect(2, 2, 4, 4), art.size(), grid, true,
		                   QRect(2, 4, 4, 2));
		CHECK(lower.cells == QRect(2, 4, 4, 2)
		          && lower.source == QRect(0, 38, 40, 38),
		      "and a clip over the lower rows takes the lower half of the"
		      " image");

		// Both bounds at once, each cutting a different edge, because a
		// single intersection is the only implementation that gets this
		// right and either-one-then-the-other does not.
		CroppedPlacement both =
		    crop_placement(QRect(18, 8, 4, 4), art.size(), grid, true,
		                   QRect(0, 8, 20, 2));
		CHECK(both.cells == QRect(18, 8, 2, 2),
		      "the grid and the clip both narrow a placement, the grid taking"
		      " the columns and the clip the rows");

		// A CLIP OF NO CELLS IS A REAL ANSWER -- draw none of it -- and it
		// is the case that decided the flag. Measured: QRect(0,0,0,0) and
		// QRect(5,5,0,0) both answer isNull() TRUE, position being no part
		// of the test, so a sentinel keyed on isNull() would read "no room
		// at all" as "no clip" and draw the whole surface. That is the fault
		// CellBuffer's own set_clip() sabotage found, which is why
		// CellImage carries a flag beside the rectangle rather than one
		// rectangle doing both jobs.
		//
		// Both spellings are asserted, so the flag is what decides it and
		// not the shape of the rectangle.
		CHECK(crop_placement(QRect(2, 2, 4, 4), art.size(), grid, true,
		                     QRect(0, 0, 0, 0)).cells.isEmpty(),
		      "a 0x0 clip draws nothing, although QRect calls it null");
		CHECK(crop_placement(QRect(2, 2, 4, 4), art.size(), grid, true,
		                     QRect(9, 9, 1, 1)).cells.isEmpty(),
		      "and a clip that misses the placement entirely draws nothing,"
		      " rather than falling back to the whole of it");

		// Wholly off screen: nothing to draw at all.
		// What an overlay's rectangle means when it is empty. The sentinel
		// for "the whole terminal" was QRectF::isNull(), which is width and
		// height both zero and says nothing about POSITION -- so a rect an
		// application COMPUTED as 0x0 at (5,5) asked for a sheet over the
		// entire terminal, while the same arithmetic producing 8x0 asked
		// for silence. One pixel apart, and neither said anything.
		//
		// Three states, asserted together, because the sentinel only means
		// something against the two cases it has to be told apart from.
		{
			Overlay fresh, positioned, sized;
			positioned.set_rect(QRectF(5, 5, 0, 0));
			sized.set_rect(QRectF(1, 2, 8, 4));
			printf("info: overlay covers_terminal: fresh %d, computed-empty"
			       " %d, sized %d\n", int(fresh.covers_terminal()),
			       int(positioned.covers_terminal()),
			       int(sized.covers_terminal()));
			CHECK(fresh.covers_terminal(),
			      "an overlay nobody has placed covers the terminal");
			CHECK(!positioned.covers_terminal(),
			      "and one placed at a point with no size does not");
			// AND SAYS SO, which is the whole value of that case. The
			// header's comment records the fault it was written for: a rect
			// COMPUTED as 0x0 at (5,5) used to be read as "the whole
			// terminal", the largest interpretation available of a value
			// that had most likely come from arithmetic that went wrong.
			// The fix makes it draw nothing instead -- and an overlay that
			// draws nothing is indistinguishable from one nobody placed,
			// so the message is the only thing that tells the application
			// its numbers were bad. Nothing asserted it.
			{
				Overlay complains;
				g_said.clear();
				QtMessageHandler prev_h = qInstallMessageHandler(keep_message);
				complains.set_rect(QRectF(5, 5, 0, 0));
				qInstallMessageHandler(prev_h);
				printf("info: an empty overlay rect said: %s\n",
				       qPrintable(g_said));
				CHECK_LOGGED(g_said.contains(QStringLiteral("empty"))
				      && g_said.contains(QStringLiteral("5")),
				      "and says the rectangle is empty, naming where it was "
				      "put, since drawing nothing looks exactly like never "
				      "having been placed");
			}
			CHECK(!sized.covers_terminal()
			      && sized.cell_rect() == QRectF(1, 2, 8, 4),
			      "and an ordinary rectangle is kept as it was given");
		}

		// An image with FEWER SOURCE PIXELS THAN CELLS. The ratio here is
		// an integer division of pixels by cells, so an image stretched
		// over more cells than it has pixels gives a zero-pixel cell, an
		// empty source rectangle, and a return all three transmitters read
		// as "wholly off screen".
		//
		// The pair is what says it: the same tiny image is drawn when it
		// sits entirely on the grid and must still be drawn when one cell
		// of it leaves. A check on the cropped case alone would pass
		// against a function that returned nothing for both.
		{
			const QSize tiny(7, 3);
			const CroppedPlacement on = crop_placement(QRect(0, 0, 8, 3), tiny, grid);
			const CroppedPlacement off = crop_placement(QRect(16, 0, 8, 3), tiny, grid);
			printf("info: a 7x3 image over 8x3 cells: whole %s, half off %s"
			       " source %dx%d\n",
			       on.cells.isEmpty() ? "dropped" : "drawn",
			       off.cells.isEmpty() ? "dropped" : "drawn",
			       off.source.width(), off.source.height());
			CHECK(!on.cells.isEmpty(),
			      "an image smaller in pixels than in cells is drawn");
			// The RECTANGLE, not merely that there is one. Four of the
			// eight cells are visible, so the source is the left half of
			// seven pixels: 4 * 7 / 8 = 3. Asserting only that it is
			// non-empty would pass against a one-pixel floor covering for
			// a ratio that had already collapsed to zero.
			CHECK(off.cells == QRect(16, 0, 4, 3)
			      && off.source == QRect(0, 0, 3, 3),
			      "and is still drawn when part of it leaves the grid");
		}

		CHECK(crop_placement(QRect(2, 30, 4, 4), art.size(), grid).cells.isEmpty(),
		      "a placement entirely off the grid is dropped");

		// kitty carries the crop as a source rectangle rather than as different
		// pixels, so the upload stays whole and upload-once survives a crop.
		const QByteArray plain = kitty_place(7);
		CHECK(!plain.contains(",x=") && !plain.contains(",w="),
		      "an uncropped re-place carries no source rectangle");
		const QByteArray cropped = kitty_place(7, 0, QRect(0, 38, 40, 38));
		CHECK(cropped.contains("x=0") && cropped.contains("y=38")
		      && cropped.contains("w=40") && cropped.contains("h=38"),
		      "a cropped re-place carries x/y/w/h into the stored image");
		CHECK(cropped.size() < 64,
		      "and is still small enough to be the upload-once path");
	}
	// The terminal's background reaches the compositor. It was a constant --
	// qRgb(16, 20, 24) -- for the whole life of this function, which haloes
	// every translucent edge darkly on a light terminal, and the value was
	// always askable: OSC 11 is in the startup query.
	//
	// Asserted as a difference rather than against a colour, because what
	// matters is that the argument is consulted at all. Pinning one value
	// would pass with the parameter ignored if the expectation happened to be
	// the old constant.
	{
		QImage translucent(4, 4, QImage::Format_ARGB32);
		translucent.fill(QColor(200, 0, 0, 120));       // half-covered: tints bg
		Qtty::CellBuffer dark(4, 2), light(4, 2);
		Qtty::compose_halfblocks(dark, translucent, QRect(0, 0, 4, 2),
		                         Qtty::TerminalGround::under(qRgb(0, 0, 0)));
		Qtty::compose_halfblocks(light, translucent, QRect(0, 0, 4, 2),
		                         Qtty::TerminalGround::under(qRgb(255, 255, 255)));
		CHECK(dark.at(0, 0).bg != light.at(0, 0).bg,
		      "a translucent pixel composites against the terminal's background");
	}

	// kitty's Unicode placeholders, checked against the WORKED EXAMPLES in
	// kitty's own specification rather than against a decoder written here.
	// A round trip through our own decoder would agree with itself and be
	// wrong together; these two literals come from the protocol document, so
	// they are the one witness this file cannot supply for itself.
	//
	// The spec prints, for image id 42 in a 2x2:
	//   \e[38;5;42m \U10EEEE\U0305\U0305  \U10EEEE\U0305\U030D
	//   \e[38;5;42m \U10EEEE\U030D\U0305  \U10EEEE\U030D\U030D
	// so a cell is the placeholder, then the ROW diacritic, then the COLUMN.
	{
		const auto cluster = [](std::initializer_list<char32_t> cps) {
			QString out;
			for (char32_t c : cps) out += QString::fromUcs4(&c, 1);
			return out;
		};
		Qtty::CellBuffer frame(4, 3);
		Qtty::compose_kitty_placeholders(frame, 42, QRect(0, 0, 2, 2));

		CHECK(frame.at(0, 0).ch == cluster({0x10EEEE, 0x0305, 0x0305}),
		      "placeholder (0,0) matches the specification's example");
		CHECK(frame.at(1, 0).ch == cluster({0x10EEEE, 0x0305, 0x030D}),
		      "and (0,1), which is row 0 column 1");
		CHECK(frame.at(0, 1).ch == cluster({0x10EEEE, 0x030D, 0x0305}),
		      "and (1,0), so the row diacritic comes first");
		CHECK(frame.at(1, 1).ch == cluster({0x10EEEE, 0x030D, 0x030D}),
		      "and (1,1)");
		// The id travels in the foreground colour: 42 is 0x00002A.
		CHECK(frame.at(0, 0).fg.kind() == Qtty::Color::Rgb
		      && (frame.at(0, 0).fg.value() & 0xFFFFFF) == 42u,
		      "the image id is carried in the foreground colour");

		// The specification's second example: id 33554474 = 42 + (2 << 24)
		// needs a third diacritic for the most significant byte, because the
		// colour carries only 24 bits. U+030E is the diacritic for 2.
		Qtty::CellBuffer wide(4, 3);
		Qtty::compose_kitty_placeholders(wide, 33554474u, QRect(0, 0, 2, 2));
		CHECK(wide.at(0, 0).ch == cluster({0x10EEEE, 0x0305, 0x0305, 0x030E}),
		      "a big id adds the most-significant-byte diacritic");
		CHECK(wide.at(1, 0).ch == cluster({0x10EEEE, 0x0305, 0x030D, 0x030E}),
		      "on every cell, not only the first");

		// THE PRODUCER'S CLIP, which this tier is the one place the buffer
		// cannot enforce: these cells go in through CellBuffer::at(), the
		// raw accessor, so a buffer clip would not refuse them and nothing
		// but this parameter can. 8.502.
		//
		// Asserted on both sides -- the cell inside the clip is written and
		// the cell outside it is untouched -- because "wrote nothing"
		// satisfies half of it and is the failure that matters least.
		Qtty::CellBuffer held(4, 3);
		Qtty::compose_kitty_placeholders(held, 42, QRect(0, 0, 2, 2), true,
		                                 QRect(0, 0, 2, 1));
		CHECK(held.at(0, 0).ch == cluster({0x10EEEE, 0x0305, 0x0305})
		      && held.at(1, 0).ch == cluster({0x10EEEE, 0x0305, 0x030D}),
		      "a clipped placement still writes the row the clip keeps");
		CHECK(held.at(0, 1).ch == QStringLiteral(" ")
		      && held.at(1, 1).ch == QStringLiteral(" "),
		      "and writes nothing in the row it does not, these cells going"
		      " in through at() where no buffer clip can refuse them");

		// has_clip false with a rectangle beside it, which is the control
		// the mosaic tier below had and this one did not -- and the
		// asymmetry cost exactly what it was there to stop. This tier was
		// left reading the rectangle whenever it was non-null while the flag
		// was threaded through everywhere else, a mechanical replacement
		// that matched nothing and said nothing; the checks above passed
		// because they pass `true` with a real rectangle, where the two
		// sentinels agree. `--validate` found the dead sabotage anchor.
		CellBuffer flagged(4, 3);
		Qtty::compose_kitty_placeholders(flagged, 42, QRect(0, 0, 2, 2), false,
		                                 QRect(0, 0, 2, 1));
		CHECK(flagged.at(0, 1).ch == frame.at(0, 1).ch
		      && flagged.at(1, 1).ch == frame.at(1, 1).ch,
		      "and has_clip false ignores the rectangle beside it, so the"
		      " flag decides and not the shape of the rectangle");

		// And the DIACRITICS are unchanged by the clip: the cell's row and
		// column are its position within cell_rect, not within the clip, so
		// a clipped placement shows the right part of the picture rather
		// than the top-left of it. A clip that renumbered would be the
		// squash fault 8.501 had to crop the image to avoid.
		CHECK(held.at(1, 0).ch == frame.at(1, 0).ch,
		      "and a kept cell carries the same row and column it would"
		      " unclipped");

		// One grapheme cluster per cell, which is what makes a placement
		// ordinary text that any Unicode-aware program moves correctly -- the
		// whole reason this mode exists.
		CHECK(frame.at(0, 0).width == 1,
		      "a placeholder cell is one cell wide");

		// The transmit is quiet, or the terminal answers into whatever host
		// application the placeholders are being printed through.
		// Filled, and valgrind is what asked for it: QImage(w, h, fmt) leaves
		// its pixels undefined, and encode_kitty_virtual() PNG-encodes them,
		// so the payload of this transmit was whatever the heap held. The
		// assertions below are about the header and passed either way, which
		// is precisely why nothing noticed.
		//
		// Two of these were already fixed this morning by a grep for
		// `QImage([0-9]` -- which matches a temporary and not a DECLARATION,
		// so it walked straight past `QImage art(2, 2, ...)`. Searching for
		// one spelling of a fault is not searching for the fault.
		QImage art(2, 2, QImage::Format_ARGB32);
		art.fill(QColor(0, 128, 255));
		const QByteArray tx = Qtty::encode_kitty_virtual(42, art, 2, 2);
		CHECK(tx.startsWith("\033_Ga=T,U=1,q=2,"),
		      "the transmit creates a virtual placement quietly");
		CHECK(tx.contains(",c=2,r=2"), "sized in cells, not pixels");
		CHECK(tx.endsWith("\033\\"), "and is a well-formed APC string");

		// An image big enough to be CHUNKED. The one above is 2x2, whose
		// PNG is far under the 4096-byte chunk, so it takes the first-chunk
		// branch and the continuation branch has never been looked at --
		// the safe side of the hazard again, in the encoder this time.
		//
		// Noise rather than a fill, because a PNG of a solid colour
		// compresses to nothing and would leave the fixture exactly where
		// the 2x2 one is. The assertion is on every chunk's CONTROL DATA:
		// kitty reads it as a comma-separated list of key=value, and a
		// chunk beginning with a comma opens with an empty item.
		QImage noise(200, 200, QImage::Format_ARGB32);
		for (int y = 0; y < noise.height(); ++y)
			for (int x = 0; x < noise.width(); ++x)
				noise.setPixel(x, y, qRgb((x * 37 + y * 91) % 256,
				                          (x * 53 + y * 17) % 256,
				                          (x * 11 + y * 73) % 256));
		const QByteArray big = Qtty::encode_kitty_virtual(7, noise, 4, 4);
		const QList<QByteArray> parts = big.split('\033');
		int chunks = 0, leading_comma = 0;
		for (const QByteArray &part : parts) {
			if (!part.startsWith('_')) continue;
			++chunks;
			// past the "_G", the control data up to the ';'
			const QByteArray ctrl = part.mid(2, part.indexOf(';') - 2);
			if (ctrl.startsWith(',')) ++leading_comma;
		}
		printf("info: a chunked virtual transmit has %d chunk(s), %d opening"
		       " with a comma\n", chunks, leading_comma);
		CHECK(chunks > 1, "a big image is sent in more than one chunk");
		CHECK(leading_comma == 0,
		      "and no chunk's control data opens with an empty item");
	}

	// The other half of section 5.7's pair: an image in the TEXT FLOW must be
	// a cell multiple or every line after it leaves the cell rows -- which
	// compounds down the document rather than showing as one wrong picture.
	{
		QTextDocument doc;
		QImage art(25, 30, QImage::Format_ARGB32);
		art.fill(Qt::red);
		doc.addResource(QTextDocument::ImageResource,
		                QUrl(QStringLiteral("art://one")), art);
		QTextCursor cur(&doc);
		cur.insertText(QStringLiteral("before "));
		QTextImageFormat sized;
		sized.setName(QStringLiteral("art://one"));
		sized.setWidth(25);
		sized.setHeight(30);
		cur.insertImage(sized);
		cur.insertText(QStringLiteral(" after"));

		// Unsized in the format: the layout would use the resource's natural
		// size and undo the rounding, so it has to be resolved and written
		// back rather than skipped.
		QTextImageFormat unsized;
		unsized.setName(QStringLiteral("art://one"));
		cur.insertImage(unsized);

		// A name that resolves to nothing at all. Rounding an unknown would
		// be inventing a number, so it is left exactly as it was.
		QTextImageFormat missing;
		missing.setName(QStringLiteral("art://absent"));
		cur.insertImage(missing);

		const int changed = Qtty::align_text_document(&doc, QSize(10, 19));
		CHECK(changed == 2, "both resolvable images are aligned and the third is not");

		QVector<QSizeF> got;
		for (QTextBlock b = doc.begin(); b != doc.end(); b = b.next())
			for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
				const QTextFragment f = it.fragment();
				if (f.isValid() && f.charFormat().isImageFormat()) {
					const QTextImageFormat i = f.charFormat().toImageFormat();
					got.append(QSizeF(i.width(), i.height()));
				}
			}
		CHECK(got.size() == 3, "the document still has its three images");
		// 25 -> 30 and 30 -> 38: rounded UP, because an image given less room
		// than it needs is cropped and a picture missing its last row is
		// worse than one with a gap under it.
		CHECK(got.value(0) == QSizeF(30, 38), "an explicit size is rounded up");
		CHECK(got.value(1) == QSizeF(30, 38),
		      "and a natural size is resolved and then rounded");
		CHECK(got.value(2) == QSizeF(0, 0), "an unresolvable image is left alone");

		// Idempotent, which is what makes it safe to call on a document that
		// has already been through it -- the obvious way to use it is on
		// every document, once, wherever they are built.
		CHECK(Qtty::align_text_document(&doc, QSize(10, 19)) == 0,
		      "running it again changes nothing");
		CHECK(Qtty::align_text_document(nullptr, QSize(10, 19)) == 0,
		      "and a null document is not a crash");
	}

	// section 5.7's image sizing, which needs the cell measured rather than
	// assumed: a half-block pixel is one cell wide and half a cell tall, so
	// treating a cell as square squashes every picture on a terminal whose
	// cells are not 1:2.
	{
		CHECK(Qtty::cells(QSize(100, 190), QSize(10, 19)) == QSize(10, 10),
		      "an exact fit is exactly that many cells");
		// Rounded up: given four cells an image needing four and a half is
		// cropped, and a picture missing its last row is worse than one with
		// a gap under it.
		CHECK(Qtty::cells(QSize(105, 200), QSize(10, 19)) == QSize(11, 11),
		      "and a partial cell is rounded up rather than cropped");
		// The discriminating pair. The same image on two terminals whose
		// cells differ must not get the same footprint -- that is the whole
		// reason the cell size is asked for.
		CHECK(Qtty::cells(QSize(160, 160), QSize(10, 20))
		          != Qtty::cells(QSize(160, 160), QSize(8, 16)),
		      "a different cell size gives a different footprint");
		// An unmeasured cell yields nothing rather than a plausible guess.
		CHECK(!Qtty::cells(QSize(100, 100), QSize()).isValid(),
		      "and with no cell size measured it answers nothing");
	}

	// design.md section 5.7's three overlay delivery strategies, none of which
	// had a test. Overlay itself is covered -- the registry, the opacity, the
	// z-order -- and the compositor path that CONSUMES that registry was not:
	// a correct class and an unexercised connection, which is the shape that
	// keeps turning up here. Found by measuring coverage across the library
	// rather than by suspecting this file: compositor.cpp was the lowest at
	// 78%, and this block was most of the gap.
	{
		struct Recorder : Qtty::ITerminalBackend, Qtty::IGraphicsOutput {
			Qtty::Capabilities caps;
			int pixels = 0, overlays = 0, cleared = 0, frames = 0;
			bool want_placement = false;
			QImage last_pixels, last_overlay;
			QPoint last_cell;
			int last_z = 0;
			// The GRID size comes from the backend, not from the window --
			// which is why resizing the widget alone left the composed frame
			// at 20x6 and the resize check failing with both halves wrong.
			QSize grid = QSize(20, 6);
			QSize size() const override { return grid; }
			Qtty::Capabilities capabilities() const override { return caps; }
			Qtty::CellBuffer cells{1, 1};
			QRegion cell_damage;
			void present(const Qtty::CellBuffer &f, const QRegion &d) override {
				++frames; cells = f; cell_damage = d;
			}
			void set_cursor(std::optional<QPoint>, Qtty::CursorShape) override {}
			void set_event_sink(Qtty::ITerminalEventSink *) override {}
			void resume() override {}
			void suspend() override {}
			QRegion last_damage;
			void present_pixels(const QImage &f, const QRegion &d) override {
				++pixels; last_pixels = f; last_damage = d;
			}
			void present_overlay(int, const QImage &i, QPoint c, int z) override {
				++overlays; last_overlay = i; last_cell = c; last_z = z;
			}
			void clear_overlay(int) override { ++cleared; }
			int again = -1;
		};

		// Reap anything an earlier case left to deleteLater() before
		// compositing. Compositor::compose() walks EVERY top-level, so a
		// widget merely awaiting deletion is still drawn and still resized --
		// and GridGuard then reports its default 640x480 as off the grid,
		// which is a fault in this suite's housekeeping rather than in the
		// code under test. Found because this is the first block here that
		// composites at all.
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		QCoreApplication::processEvents();

		const auto drive = [&](Qtty::Capabilities::GraphicsMode mode, Recorder &rec) {
			rec.caps.graphics = mode;
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(20, 6));
			win.show();
			QCoreApplication::processEvents();
			Qtty::InputRouter router(&win);
			Qtty::Compositor comp(&win, &router);
			Qtty::FrameScheduler sched(&rec, &comp, &win);
			if (rec.want_placement) {
				auto *plot = new Qtty::PixelSurface(&win);
				plot->setGeometry(0, 0, GridMetrics::cw() * 3, GridMetrics::ch() * 2);
				plot->show();
				QCoreApplication::processEvents();
			}
			sched.render_now();
			// A frame in which nothing moved sends nothing, an overlay's
			// picture included (8.826); one whose overlay has a new picture
			// does, and that is what the rest of this waits for.
			const int once = rec.frames + rec.pixels + rec.overlays;
			sched.render_now();
			rec.again = rec.frames + rec.pixels + rec.overlays - once;
			const auto shown = Overlay::visible_overlays();
			for (Overlay *o : shown) o->set_image(o->image().copy());
			// The coalescing path, which render_now() bypasses. A frame ASKED
			// for rather than taken is how every frame after the first one
			// arrives, and it was the other half of this file's coverage gap.
			//
			// Waited on the total, not on rec.frames. A software tier calls
			// present_pixels() and never present(), so `rec.frames < 2` was
			// permanently true there: the loop always ran to its bound, and
			// whatever the 16 ms coalescing timer and the 100 ms idle tick
			// delivered while it spun landed in the counts asserted below.
			// Measured -- with a wait long enough for the timers to fire, a
			// software tier reported three pixel frames and KittyAlpha two
			// overlays, against assertions demanding exactly one of each.
			// Forty non-blocking passes usually finish inside 16 ms, so the
			// checks passed most of the time and failed about one run in ten.
			const int before = rec.frames + rec.pixels;
			sched.request_frame();
			QElapsedTimer waited;
			waited.start();
			while (waited.elapsed() < 200 && rec.frames + rec.pixels == before)
				QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
		};

		QImage art(GridMetrics::cw() * 4, GridMetrics::ch() * 2,
		           QImage::Format_ARGB32);
		art.fill(QColor(200, 40, 40, 255));
		Overlay ov;
		ov.set_image(art);
		ov.set_rect(QRectF(1, 1, 4, 2));
		ov.set_z(3);
		ov.show();
		CHECK(Overlay::visible_overlays().size() == 1, "the overlay is registered");

		// KittyAlpha: the terminal blends. Text stays live text underneath,
		// which is the only tier where that is true and the reason the table
		// calls it the one native path.
		Recorder alpha;
		drive(Qtty::Capabilities::KittyAlpha, alpha);
		// How many frames arrive is a property of how many this fixture asked
		// for and of when two timers fired; WHAT each one ships is the
		// property under test. The discriminating half stays exact -- this
		// tier ships no pixels at all, and the software tiers ship no overlay
		// at all -- and only the count of the expected kind is relaxed.
		// Two, not one, and not "at least one": the fixture takes one frame
		// with render_now() and ASKS for a second through the coalescing
		// timer, so a count below two would mean the wait gave up and the
		// coalescing path -- the way every frame after the first one arrives
		// -- went unexercised while the check still passed. More than two is
		// the idle tick and is not a fault.
		CHECK(alpha.overlays >= 2 && alpha.pixels == 0,
		      "KittyAlpha ships the overlay to the terminal, unrasterised");
		CHECK(alpha.again == 0,
		      "and a frame in which nothing moved sends none of it again");
		CHECK(alpha.last_cell == QPoint(1, 1) && alpha.last_z == 3,
		      "with its own cell position and z");

		// The composited picture is kept between frames now, so only the
		// damaged cells are rasterised into it. The one event that makes
		// every pixel in it wrong at once is a RESIZE, and the buffer is
		// discarded then -- untested until here, and the leg of that change
		// least covered by anything else: rasterize_into() is proven against
		// a full render, and pixel_damage() against what moved, but nothing
		// asked what happens when the grid changes shape under a buffer that
		// outlives frames.
		//
		// Asserted on the SIZE handed over, which a stale buffer cannot get
		// right. Both sizes, because "it is 30x8 at the end" is satisfied by
		// a run that was never 20x6.
		{
			// An overlay of its own: software_composite is gated on one
			// being visible, so without it this path is never taken and the
			// check fails for the wrong reason. It did, on the first run --
			// and the paired `before ==` half is what said so, by reporting
			// that the FIRST render never produced a 20x6 image either.
			QImage art(4 * GridMetrics::cw(), 2 * GridMetrics::ch(),
			           QImage::Format_ARGB32);
			art.fill(QColor(40, 200, 40, 255));
			Overlay rov;
			rov.set_image(art);
			rov.set_rect(QRectF(1, 1, 4, 2));
			rov.show();

			Recorder rs;
			rs.caps.graphics = Qtty::Capabilities::Sixel;
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(20, 6));
			win.show();
			QCoreApplication::processEvents();
			Qtty::InputRouter router(&win);
			Qtty::Compositor comp(&win, &router);
			Qtty::FrameScheduler sched(&rs, &comp, &win);
			auto *plot = new Qtty::PixelSurface(&win);
			plot->setGeometry(0, 0, GridMetrics::cw() * 3, GridMetrics::ch() * 2);
			plot->show();
			QCoreApplication::processEvents();
			sched.render_now();
			const QSize before = rs.last_pixels.size();
			rs.grid = QSize(30, 8);          // the terminal, not the widget
			win.resize(GridMetrics::cells(30, 8));
			QCoreApplication::processEvents();
			sched.render_now();
			// The sizes are PRINTED on failure, not just the condition. Two
			// QSize comparisons behind one boolean cannot separate "the
			// first render never happened" from "the second kept the old
			// size" from "the grid never changed" -- and this check was
			// diagnosed by guessing twice before that mattered enough to
			// fix.
			const QSize want_before(20 * GridMetrics::cw(), 6 * GridMetrics::ch());
			const QSize want_after(30 * GridMetrics::cw(), 8 * GridMetrics::ch());
			if (before == want_before && rs.last_pixels.size() == want_after)
				printf("PASS: a resized grid discards the kept picture and"
				       " rebuilds it\n");
			else {
				printf("FAIL: a resized grid discards the kept picture and"
				       " rebuilds it\n"
				       "      condition: before %dx%d (want %dx%d),"
				       " after %dx%d (want %dx%d)\n",
				       before.width(), before.height(),
				       want_before.width(), want_before.height(),
				       rs.last_pixels.size().width(),
				       rs.last_pixels.size().height(),
				       want_after.width(), want_after.height());
				++fails;
			}
		}

		// The placement the fixture creates is three cells by two at the
		// origin, and a region that swallowed the screen would satisfy the
		// first half of this while costing the whole frame.
		const auto rec_damage_ok = [](const QRegion &d) {
			return covers(d, QRect(0, 0, 3, 2)) && !d.contains(QPoint(19, 5));
		};

		// Sixel, iTerm2 and plain Kitty cannot blend over text, so the plane
		// composites in software and hands over one finished frame.
		for (auto mode : {Qtty::Capabilities::Sixel, Qtty::Capabilities::ITerm2,
			                  Qtty::Capabilities::Kitty}) {
			Recorder soft;
			// With a PLACEMENT in the frame as well as an overlay: the software
			// path draws both onto the rasterised frame, and an overlay-only
			// case leaves the placement half of it unrun.
			soft.want_placement = true;
			drive(mode, soft);
			const bool ok = soft.pixels >= 2 && soft.overlays == 0
			             && soft.last_pixels.size()
			                == QSize(20 * GridMetrics::cw(), 6 * GridMetrics::ch());
			printf("%s: tier %d composites in software into one full frame\n",
			       ok ? "PASS" : "FAIL", int(mode));
			if (!ok) ++fails;
			// The region covers the placement's cells and is not the whole
			// screen. Both halves are real -- a region that returned
			// everything would satisfy the first and undo the crop entirely,
			// silently, with every correctness assertion still green.
			//
			// **It does NOT test that placements are in the union**, and the
			// first version of this comment claimed it did. Measured: the
			// damage here is three rectangles across rows 0 to 2, and taking
			// placements OUT of the union leaves this green, because the
			// cell diff already covers those cells -- the fixture's
			// PixelSurface is a child widget whose own painting changes
			// them.
			//
			// The case the union exists for is a placement whose cells do
			// NOT change while it moves, which cell_paint's drawPixmap makes
			// possible: at two cells or more it appends a placement and
			// writes no cell content, so a surface that paints only pixels
			// leaves the cells to whatever is behind it. This fixture cannot
			// reach that, and project.md records it as uncovered rather than
			// letting a green line stand in for it.
			// The overlay is IN the picture. Nothing asserted the image's
			// CONTENT -- the checks above pin its size and the counts, so a
			// composite that silently dropped the overlay would pass all of
			// them -- and the clip introduced with the persistent buffer is
			// exactly the kind of change that could drop it. The overlay is
			// opaque red at cells (1,1) 4x2, so its middle must be red.
			const QImage &img = soft.last_pixels;
			const QPoint mid((1 + 2) * GridMetrics::cw(),
			                 (1 + 1) * GridMetrics::ch());
			const QRgb at_overlay = img.isNull() ? 0u : img.pixel(mid);
			const bool painted = !img.isNull()
			    && qRed(at_overlay) > 150 && qGreen(at_overlay) < 100
			    && qBlue(at_overlay) < 100;
			printf("%s: tier %d paints the overlay into the picture\n",
			       painted ? "PASS" : "FAIL", int(mode));
			if (!painted) {
				printf("      condition: pixel at %d,%d is %d,%d,%d\n",
				       mid.x(), mid.y(), qRed(at_overlay), qGreen(at_overlay),
				       qBlue(at_overlay));
				++fails;
			}

			const bool covered = rec_damage_ok(soft.last_damage);
			printf("%s: tier %d damages the placement's cells, and not the"
			       " screen\n",
			       covered ? "PASS" : "FAIL", int(mode));
			if (!covered) ++fails;
		}

		// THE LAST ROW, which scrolls the screen where a sixel reaches it. It
		// goes out as cells instead: its own text, the overlay over it in half
		// blocks. iTerm2 is told a size in cells and has the whole frame.
		for (auto mode : {Qtty::Capabilities::Sixel, Qtty::Capabilities::ITerm2}) {
			Recorder rec;
			rec.caps.graphics = mode;
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(20, 6));
			auto *low = new QLabel(QStringLiteral("status line"), &win);
			low->setGeometry(QRect(GridMetrics::cells(6, 5).width(),
			                       GridMetrics::cells(6, 5).height(),
			                       GridMetrics::cw() * 12, GridMetrics::ch()));
			win.show();
			QCoreApplication::processEvents();
			ov.set_rect(QRectF(1, 4, 4, 2));
			Qtty::InputRouter router(&win);
			Qtty::Compositor comp(&win, &router);
			Qtty::FrameScheduler sched(&rec, &comp, &win);
			sched.render_now();
			const QRect last(0, 5, 20, 1);
			if (mode == Qtty::Capabilities::ITerm2) {
				CHECK(rec.pixels == 1 && rec.frames == 0
				      && covers(rec.last_damage, last),
				      "while iTerm2 has the last row in its picture");
				continue;
			}
			QString text;
			for (int x = 0; x < rec.cells.cols() && rec.cells.rows() > 5; ++x)
				text += rec.cells.at(x, 5).ch;
			CHECK(rec.pixels == 1 && !rec.last_damage.intersects(last)
			      && covers(rec.last_damage, QRect(0, 0, 20, 5)),
			      "a sixel frame ends above the last row, where it would scroll"
			      " the screen");
			CHECK(rec.frames == 1 && rec.cell_damage == QRegion(last)
			      && text.contains(QStringLiteral("status line"))
			      && text.count(QChar(0x2580)) == 4,
			      "and that row goes out as text, with the overlay in half"
			      " blocks");
		}
		ov.set_rect(QRectF(1, 1, 4, 2));

		// NoGraphics and Halfblocks: a pure L2 transform, so the overlay
		// becomes cells and nothing is shipped as pixels at all. This is the
		// tier that reaches every backend without backend changes.
		Recorder blocks;
		drive(Qtty::Capabilities::Halfblocks, blocks);
		CHECK(blocks.pixels == 0 && blocks.overlays == 0,
		      "Halfblocks ships no pixels, being cells already");

		ov.hide();
		CHECK(Overlay::visible_overlays().isEmpty(), "and it deregisters on hide");

		// An overlay that goes away has to be RETIRED from the terminal.
		// Overlay ids are indices into the z-sorted visible list, so a
		// shrinking list leaves a tail of placements the terminal is still
		// showing, and nothing about a smaller list removes them.
		// clear_overlay() had existed since the tier was written with no
		// caller anywhere in src/ -- the same shape as the unicode
		// placeholder mode, found the same way.
		//
		// Measured on a screen capture before the fix: an overlay presented
		// and then dropped stayed on the terminal at full size, 2592 px of
		// it, for as long as the program ran.
		//
		// One scheduler across two frames, deliberately. `drive()` builds a
		// fresh one per call, so its `live_overlay_ids_` starts at zero
		// every time and the retire path is unreachable from it.
		{
			Recorder rec;
			rec.caps.graphics = Qtty::Capabilities::KittyAlpha;
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(20, 6));
			win.show();
			QCoreApplication::processEvents();
			Qtty::InputRouter router(&win);
			Qtty::Compositor comp(&win, &router);
			Qtty::FrameScheduler sched(&rec, &comp, &win);

			Overlay going;
			going.set_image(art);
			going.set_rect(QRectF(1, 1, 4, 2));
			going.set_z(3);
			going.show();
			sched.render_now();
			const int sent = rec.overlays, cleared_before = rec.cleared;

			going.hide();
			sched.render_now();

			printf("info: %d overlay(s) transmitted, %d retired after the"
			       " hide\n", sent, rec.cleared - cleared_before);
			CHECK(sent >= 1 && cleared_before == 0 && rec.cleared >= 1,
			      "an overlay that goes away is retired from the terminal");
		}

		// AND THE RECOVERY PATH RETIRES THEM TOO, which nothing reached.
		//
		// FrameScheduler::redraw() is the recourse for a screen corrupted
		// by something this library did not do -- another process writing
		// to the tty, a sequence dropped over a slow link -- where prev_
		// describes a screen that no longer exists and every cell diffs to
		// nothing. It drops prev_ and prev_overlays_, clears every live
		// overlay id, and re-renders.
		//
		// That loop had never run. Coverage put `gfx->clear_overlay(id)`
		// inside redraw() at zero executions while the retire loop above
		// was exercised -- so the two paths that call the same method were
		// covered one of two, and the uncovered one is the RECOVERY path.
		// What it would hide is the fault redraw() exists to fix: a ghost
		// image left at full size on a screen the program has just
		// repaired, which is 8.237's handover fault arriving without a
		// handover to notice it.
		//
		// TWO overlays, deliberately. A loop that cleared one, or that
		// stopped at the first id, would satisfy a one-overlay fixture and
		// leave the second ghost on the terminal -- and `live_overlay_ids_`
		// is a count used as an exclusive bound, which is exactly where an
		// off-by-one lives.
		{
			Recorder rec;
			rec.caps.graphics = Qtty::Capabilities::KittyAlpha;
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(20, 6));
			win.show();
			QCoreApplication::processEvents();
			Qtty::InputRouter router(&win);
			Qtty::Compositor comp(&win, &router);
			Qtty::FrameScheduler sched(&rec, &comp, &win);

			Overlay lower, upper;
			lower.set_image(art);
			lower.set_rect(QRectF(1, 1, 4, 2));
			lower.set_z(1);
			lower.show();
			upper.set_image(art);
			upper.set_rect(QRectF(8, 2, 4, 2));
			upper.set_z(2);
			upper.show();
			sched.render_now();
			const int live = rec.overlays, cleared_before = rec.cleared;
			const int frames_before = rec.frames;

			sched.redraw();

			printf("info: %d overlay(s) live, %d retired by redraw(), %d"
			       " extra frame(s)\n", live, rec.cleared - cleared_before,
			       rec.frames - frames_before);
			CHECK(live >= 2 && cleared_before == 0
			      && rec.cleared - cleared_before >= 2,
			      "redraw() retires EVERY live overlay, a count used as an"
			      " exclusive bound being where an off-by-one would leave"
			      " the last one on the terminal");
			CHECK(rec.frames - frames_before >= 1,
			      "and re-renders afterwards, which is what makes it a"
			      " recovery rather than a clearing");
		}
	}

	// ---- the terminal's own ground, at the sites it never reached ----
	//
	// `Capabilities::background` has carried the OSC 11 reply since the
	// graphics negotiation needed something to composite an image's alpha
	// against, and its own header says why -- "guessing black on a light
	// terminal haloes every icon". It reached ONE of the three places that
	// paint a ground: the `CellImage` mosaic in ansi_backend.cpp. The overlay
	// fallback here omitted the argument and took the default, and
	// rasterize_into() carried the two constants as locals. section 8.250.
	//
	// Driven through FrameScheduler rather than by calling the primitives,
	// and that is the whole point of the fixture: the primitives were never
	// wrong. compose_halfblocks() painted exactly the ground it was handed
	// and rasterize_into() exactly the one it was compiled with, so a check
	// that called either of them directly passed before the fix and after
	// it, and the four checks below are the only shape that can tell the two
	// apart -- they ask what the COMPOSITOR asks for.
	{
		struct Ground : Qtty::ITerminalBackend, Qtty::IGraphicsOutput {
			Qtty::Capabilities caps;
			QSize grid = QSize(12, 4);
			Qtty::CellBuffer cells{1, 1};
			QImage pixels;
			QSize size() const override { return grid; }
			Qtty::Capabilities capabilities() const override { return caps; }
			void present(const Qtty::CellBuffer &f, const QRegion &) override {
				cells = f;
			}
			void present_pixels(const QImage &f, const QRegion &) override {
				pixels = f;
			}
			void present_overlay(int, const QImage &, QPoint, int) override {}
			void clear_overlay(int) override {}
			void set_cursor(std::optional<QPoint>, Qtty::CursorShape) override {}
			void set_event_sink(Qtty::ITerminalEventSink *) override {}
			void resume() override {}
			void suspend() override {}
		};

		// Reap anything an earlier case left to deleteLater() before
		// compositing, for the reason the overlay block above says: compose()
		// walks every top-level, so a widget merely awaiting deletion is
		// still drawn and still resized, and GridGuard then reports its
		// default geometry as off the grid.
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		QCoreApplication::processEvents();

		// Half transparent rather than opaque: an opaque overlay takes the
		// block-glyph branch, which replaces the cell outright and never
		// consults the ground at all. The tint branch is the one the halo
		// lives in.
		QImage tint(4 * GridMetrics::cw(), 2 * GridMetrics::ch(),
		            QImage::Format_ARGB32);
		tint.fill(QColor(200, 0, 0, 120));

		const auto drive = [&](Ground &rec,
		                       Qtty::Capabilities::GraphicsMode mode) {
			rec.caps.graphics = mode;
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(12, 4));
			win.show();
			QCoreApplication::processEvents();
			Qtty::InputRouter router(&win);
			Qtty::Compositor comp(&win, &router);
			Qtty::FrameScheduler sched(&rec, &comp, &win);
			// Scoped to the call, so each run composites exactly one overlay
			// and the registry is empty again on the way out. The software
			// tier is gated on an overlay being visible, so without one the
			// rasteriser branch is never entered and the checks below would
			// pass for the wrong reason.
			Overlay ov;
			ov.set_image(tint);
			ov.set_rect(QRectF(1, 1, 4, 2));
			ov.show();
			sched.render_now();
		};

		// A light terminal that answered both queries, and one that answered
		// neither. The pair is what makes the assertions RELATIONAL: pinning
		// a colour would be pinning the arithmetic of one blend, and would
		// pass with the ground ignored whenever the expectation happened to
		// be the old constant.
		Qtty::Capabilities light;
		light.background_known = true;  light.background = QColor(255, 255, 255);
		light.foreground_known = true;  light.foreground = QColor(0, 0, 0);

		// The library's own 601 luminance, which is what section 8.243 chose
		// and what has_minimum_contrast() already uses. A second one here
		// would be a fourth copy of a constant this workspace has settled.
		const auto lum = [](QRgb v) { return Color::rgb(v).luminance(false); };
		const int ground = lum(light.background.rgb());

		Ground halo_answered, halo_silent;
		halo_answered.caps = light;
		drive(halo_answered, Qtty::Capabilities::Halfblocks);
		drive(halo_silent, Qtty::Capabilities::Halfblocks);
		const Cell &ha = halo_answered.cells.at(2, 1);
		const Cell &hs = halo_silent.cells.at(2, 1);
		const int ha_lum = ha.bg.kind() == Color::Rgb ? lum(ha.bg.value()) : -1;
		const int hs_lum = hs.bg.kind() == Color::Rgb ? lum(hs.bg.value()) : -1;
		printf("info: a translucent overlay composites to %06x (luminance"
		       " %d) with the ground answered and %06x (%d) with it silent,"
		       " against a ground of luminance %d\n",
		       unsigned(ha.bg.kind() == Color::Rgb ? ha.bg.value() & 0xffffffu : 0u),
		       ha_lum,
		       unsigned(hs.bg.kind() == Color::Rgb ? hs.bg.value() & 0xffffffu : 0u),
		       hs_lum, ground);
		CHECK(ha_lum >= 0 && hs_lum >= 0
		      && qAbs(ha_lum - ground) < qAbs(hs_lum - ground),
		      "a translucent overlay is composited against the terminal's own"
		      " ground");

		Ground rast_answered, rast_silent;
		rast_answered.caps = light;
		drive(rast_answered, Qtty::Capabilities::Sixel);
		drive(rast_silent, Qtty::Capabilities::Sixel);
		// The middle of a cell the overlay does not reach and no widget
		// paints, which is a Color::Default cell -- the default CellTheme
		// leaves every surface role at Color::Default and the fill is erased
		// rather than painted, so what shows there is the GROUND and nothing
		// else.
		const QPoint plain(10 * GridMetrics::cw() + GridMetrics::cw() / 2,
		                   3 * GridMetrics::ch() + GridMetrics::ch() / 2);
		const QRgb ra = rast_answered.pixels.isNull()
		    ? 0u : QRgb(rast_answered.pixels.pixel(plain) & 0xffffffu);
		const QRgb rs = rast_silent.pixels.isNull()
		    ? 0u : QRgb(rast_silent.pixels.pixel(plain) & 0xffffffu);
		printf("info: a Color::Default cell rasterises to %06x with the"
		       " ground answered and %06x with it silent\n",
		       unsigned(ra), unsigned(rs));
		CHECK(!rast_answered.pixels.isNull() && !rast_silent.pixels.isNull()
		      && qAbs(lum(ra) - ground) < qAbs(lum(rs) - ground),
		      "a Color::Default cell rasterises on the terminal's own ground");

		// Abstention, and it is not a formality: a fix that used the
		// capability unconditionally would regress every terminal that stays
		// silent, and nothing above would say so -- both relational checks
		// are satisfied by a silent run that changed as well, as long as it
		// changed less. These two pin the silent case to the exact constants
		// the tree had before it was asked, so the asymmetry section 8.243
		// settled survives: no answer is not a licence to guess.
		CHECK(rs == QRgb(qRgb(16, 20, 24) & 0xffffffu),
		      "a terminal that answered neither query keeps the rasteriser's"
		      " own ground");
		// 0x660a0c is (200, 0, 0) at alpha 120 over (16, 20, 24), and it is
		// pinned rather than recomputed here on purpose: a blend recomputed
		// in the check is the check agreeing with the code it is checking.
		// The number was read out of the UNFIXED tree before any of this
		// landed, so it is what the library did, not what it now says it
		// does.
		CHECK(hs.bg.kind() == Color::Rgb && (hs.bg.value() & 0xffffffu) == 0x660a0cu,
		      "and the overlay fallback keeps its own, unchanged");

		// A terminal that answered OSC 11 and not OSC 10, which is what this
		// suite's own pty fixture is: it replies to the background query and
		// to nothing else. The two consumers part company here on purpose.
		//
		// Compositing alpha needs ONE colour and the background alone is a
		// complete answer to it, so half an answer is still better than the
		// guess. Rasterising a Color::Default cell paints a background AND
		// the text on it, and what makes that legible is the RELATIONSHIP
		// between the two -- so a real background under a guessed foreground
		// is the one combination that can come out unreadable, and the pair
		// abstains together. Same asymmetry as 8.243: a wrong light is plain,
		// a wrong dark cannot be read.
		Ground half_halo, half_rast;
		half_halo.caps.background_known = true;
		half_halo.caps.background = QColor(255, 255, 255);
		half_rast.caps = half_halo.caps;
		drive(half_halo, Qtty::Capabilities::Halfblocks);
		drive(half_rast, Qtty::Capabilities::Sixel);
		const Cell &hh = half_halo.cells.at(2, 1);
		// Two halves, and the second is what stops this passing for the
		// wrong reason: equal to the fully-answered run says the half answer
		// was not discarded, and nearer the ground than the silent run says
		// the fully-answered run itself was not the guess. Without the
		// second, a library that ignored the capability everywhere would
		// satisfy the first, both runs being the same constant.
		const int hh_lum = hh.bg.kind() == Color::Rgb ? lum(hh.bg.value()) : -1;
		CHECK(hh.bg.kind() == Color::Rgb && hh.bg.value() == ha.bg.value()
		      && qAbs(hh_lum - ground) < qAbs(hs_lum - ground),
		      "the background alone is enough to composite an overlay"
		      " against");
		CHECK(!half_rast.pixels.isNull()
		      && QRgb(half_rast.pixels.pixel(plain) & 0xffffffu)
		         == QRgb(qRgb(16, 20, 24) & 0xffffffu),
		      "and is not enough to rasterise a cell, which needs the pair");

		// THE KEPT PIXEL BUFFER, under a ground that moves. Every case above
		// drives one frame through a fresh compositor, which is the one
		// arrangement in which this cannot go wrong: the buffer is filled
		// with the background and then repainted only where the damage says,
		// so the fill is the only thing that ever writes an undamaged cell
		// -- and on a first frame every cell is damaged.
		//
		// A ground that moved mid-run was unreachable until the backend
		// learned to re-ask it at a handover, which is why a resize was the
		// only thing that discarded the buffer. Two frames through ONE
		// compositor, with a SMALL damage rectangle on the second, is the
		// only shape that can ask the question: with no damage at all the
		// rasteriser is handed the whole grid and repaints it by accident.
		{
			Ground rec;
			rec.caps.graphics = Qtty::Capabilities::Sixel;
			rec.caps.background_known = true;
			rec.caps.background = QColor(0, 0, 0);
			rec.caps.foreground_known = true;
			rec.caps.foreground = QColor(255, 255, 255);
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(12, 4));
			// One cell of text at the far corner from `plain`, so that
			// changing it damages a rectangle the check reads outside of.
			QLabel spot(QStringLiteral("a"), &win);
			spot.move(0, 0);
			win.show();
			QCoreApplication::processEvents();
			Qtty::InputRouter router(&win);
			Qtty::Compositor comp(&win, &router);
			Qtty::FrameScheduler sched(&rec, &comp, &win);
			Overlay ov;
			ov.set_image(tint);
			ov.set_rect(QRectF(1, 1, 4, 2));
			ov.show();
			sched.render_now();
			const QRgb was = QRgb(rec.pixels.pixel(plain) & 0xffffffu);
			// The terminal answers with a light background, which is the
			// theme toggle the handover re-ask exists to catch, and one cell
			// changes with it.
			rec.caps.background = QColor(255, 255, 255);
			rec.caps.foreground = QColor(0, 0, 0);
			spot.setText(QStringLiteral("b"));
			QCoreApplication::processEvents();
			sched.render_now();
			const QRgb now = QRgb(rec.pixels.pixel(plain) & 0xffffffu);
			printf("info: an undamaged cell reads %06x before the ground"
			       " moves and %06x after\n", unsigned(was), unsigned(now));
			CHECK(lum(was) < 60 && lum(now) > 200,
			      "a ground that moves discards the kept pixel buffer, an"
			      " undamaged cell having nothing else left to repaint it");
		}
	}

	// THE PRODUCER'S CLIP, in the mosaic tier. Like the placeholder tier it
	// writes through CellBuffer::at(), so a buffer clip would not refuse
	// these cells either. 8.502.
	//
	// The image is two colours, top half and bottom half, which is what
	// tells a clip from a squash: a cell kept by the clip has to carry the
	// colour it would carry unclipped, because the sampling is derived from
	// the cell's position within cell_rect and a clip must not renumber it.
	// Narrowing the sampling with the clip is the squash fault 8.501 had to
	// crop the image to avoid, and it would show here as the top colour in
	// every kept row.
	{
		QImage banded(4, 4, QImage::Format_ARGB32);
		banded.fill(Qt::transparent);
		for (int y = 0; y < 4; ++y)
			for (int x = 0; x < 4; ++x)
				banded.setPixelColor(x, y, y < 2 ? QColor(255, 0, 0, 255)
				                                 : QColor(0, 0, 255, 255));
		const TerminalGround ground = TerminalGround::under(qRgb(0, 0, 0));
		CellBuffer full(4, 2);
		compose_halfblocks(full, banded, QRect(0, 0, 4, 2), ground);
		CellBuffer lower(4, 2);
		compose_halfblocks(lower, banded, QRect(0, 0, 4, 2), ground, true,
		                   QRect(0, 1, 4, 1));
		CHECK(lower.at(0, 0).ch == QStringLiteral(" "),
		      "a clipped mosaic leaves the row the clip excludes alone");
		CHECK(lower.at(0, 1).ch == full.at(0, 1).ch
		      && lower.at(0, 1).fg == full.at(0, 1).fg
		      && lower.at(0, 1).bg == full.at(0, 1).bg,
		      "and a kept cell is byte-for-byte the cell it would be"
		      " unclipped, so the clip hides part of a picture rather than"
		      " compressing all of it");
		CHECK(qBlue(lower.at(0, 1).fg.value()) > 200
		      && qRed(lower.at(0, 1).fg.value()) < 60,
		      "which for a two-banded image means the kept row carries the"
		      " band that belongs there");
		// has_clip false and a rectangle beside it: the flag decides, so the
		// rectangle is not read. Without this the two checks above pass
		// against an implementation that consults the rectangle whenever it
		// is non-null, which is the sentinel CellImage::clip deliberately
		// does not use.
		CellBuffer ignored(4, 2);
		compose_halfblocks(ignored, banded, QRect(0, 0, 4, 2), ground, false,
		                   QRect(0, 1, 4, 1));
		CHECK(ignored.at(0, 0).ch == full.at(0, 0).ch,
		      "and has_clip false ignores the rectangle beside it entirely");
	}

	// The mosaic tier in the three configurations nothing reached, found by
	// rendering them and reading the cells (project.md section 0d).
	{
		// The half-covered edge: one of a cell's two vertical samples is
		// opaque and the other is not. Both branches above it were covered --
		// wholly opaque, and translucent over text -- and this one was
		// measured unreachable by the suite rather than by the code, which is
		// section 7.9's coverage residue rather than a missing feature.
		//
		// The image is eight rows over two cell rows, so each cell samples
		// image rows at a quarter and three quarters of its own height. Paint
		// the first two rows and the last two and the edge falls INSIDE a
		// cell in both directions, which is what the earlier version of this
		// got wrong: painting the top HALF of the image covers cell row 0
		// entirely and takes the opaque branch.
		QImage img(4, 8, QImage::Format_ARGB32);
		img.fill(Qt::transparent);
		for (int y = 0; y < 2; ++y)
			for (int x = 0; x < 4; ++x)
				img.setPixelColor(x, y, QColor(255, 0, 0, 255));
		for (int y = 6; y < 8; ++y)
			for (int x = 0; x < 4; ++x)
				img.setPixelColor(x, y, QColor(0, 255, 0, 255));
		CellBuffer edge(4, 2);
		edge.text(0, 0, QStringLiteral("abcd"));
		edge.text(0, 1, QStringLiteral("efgh"));
		compose_halfblocks(edge, img, QRect(0, 0, 4, 2),
		                   TerminalGround::under(qRgb(0, 0, 0)));
		CHECK(edge.at(0, 0).ch == QStringLiteral("▀")
		      && edge.at(0, 1).ch == QStringLiteral("▄"),
		      "a half-covered cell takes the block of the covered half");
		CHECK(edge.at(0, 0).fg.kind() == Color::Rgb
		      && qRed(edge.at(0, 0).fg.value()) > 200
		      && edge.at(0, 1).fg.kind() == Color::Rgb
		      && qGreen(edge.at(0, 1).fg.value()) > 200,
		      "and the colour of that half, not of the empty one");
		// The uncovered half keeps the background behind it. Asserted because
		// the opaque branch one line up DOES set bg, so a half-covered cell
		// falling into it would still draw a block of the right colour and
		// paint the empty half solid.
		CHECK(edge.at(0, 0).bg.kind() == Color::Default
		      && edge.at(0, 1).bg.kind() == Color::Default,
		      "and leaves the uncovered half showing what is behind it");

		// A placement clipped at the top-left must show the BOTTOM-RIGHT of
		// its image. Compositing the whole thing and then the same thing
		// shifted two cells off-screen, the surviving cells have to equal the
		// corresponding cells of the unclipped frame -- which is what says
		// the image was cropped rather than moved. A gradient, because a flat
		// fill cannot tell the two apart.
		QImage grad(4, 4, QImage::Format_ARGB32);
		for (int y = 0; y < 4; ++y)
			for (int x = 0; x < 4; ++x)
				grad.setPixelColor(x, y, QColor(x * 60, y * 60, 0, 255));
		CellBuffer whole(4, 4), clipped(4, 4);
		compose_halfblocks(whole, grad, QRect(0, 0, 4, 4),
		                   TerminalGround::under(qRgb(0, 0, 0)));
		compose_halfblocks(clipped, grad, QRect(-2, -2, 4, 4),
		                   TerminalGround::under(qRgb(0, 0, 0)));
		CHECK(clipped.at(0, 0).fg == whole.at(2, 2).fg
		      && clipped.at(1, 1).fg == whole.at(3, 3).fg,
		      "a placement clipped at the top-left shows its bottom-right");
		// The CELLS beyond it, glyph and ground both. Half-block composition
		// writes a background as readily as a glyph -- see the transparency
		// case below, where that is the whole of what a disabled guard did
		// -- so a cell past the placement with a Default ground is the claim
		// and `ch == " "` is half of it.
		CHECK(clipped.at(2, 0).ch == QStringLiteral(" ")
		      && clipped.at(0, 2).ch == QStringLiteral(" ")
		      && clipped.at(2, 0).bg.kind() == Color::Default
		      && clipped.at(0, 2).bg.kind() == Color::Default,
		      "and nothing beyond where the placement ends");

		// A null image draws nothing, QUIETLY. The sampling clamps to
		// width() - 1, which is -1 when there is no width, and
		// QImage::pixel() answers an out-of-range coordinate with a qWarning
		// -- so this used to print two warnings per cell, into the stderr
		// that in a TUI is the terminal being drawn. Counting the messages is
		// the only way to see it: the buffer is untouched either way, so
		// every assertion about the CELLS passes against the defect.
		g_messages = 0;
		QtMessageHandler previous = qInstallMessageHandler(count_message);
		CellBuffer quiet(4, 2);
		quiet.text(0, 0, QStringLiteral("abcd"));
		compose_halfblocks(quiet, QImage(), QRect(0, 0, 4, 2),
		                   TerminalGround::under(qRgb(0, 0, 0)));
		qInstallMessageHandler(previous);
		CHECK(g_messages == 0 && quiet.at(0, 0).ch == QStringLiteral("a"),
		      "a null image composites nothing and says nothing");
	}


	// AN ICON, through the tier that composes one. This family was asserted
	// against CellPaintEngine::drawPixmap()'s substitution until the "too
	// small to be a picture" rule moved to the backend; the properties are
	// the same and the composer under them is compose_halfblocks(), which is
	// what a terminal with no graphics protocol runs on every placement.
	//
	// The block carries the image's colour. Two icons differing only in
	// colour -- a red status light and a grey one -- came out as the same
	// default-coloured smudge, so a row of them said nothing.
	{
		const TerminalGround ground = TerminalGround::from(Capabilities{});
		auto compose = [&](const QColor &fill, CellBuffer &b) {
			QImage im(GridMetrics::cw(), GridMetrics::ch(),
			          QImage::Format_ARGB32);
			im.fill(fill);
			compose_halfblocks(b, im, QRect(0, 0, 1, 1), ground);
		};
		CellBuffer red(2, 1), grey(2, 1);
		compose(QColor(220, 40, 40), red);
		compose(QColor(90, 90, 90), grey);
		CHECK(red.at(0, 0).ch == QStringLiteral("▀")
		      && grey.at(0, 0).ch == QStringLiteral("▀")
		      && red.at(0, 0).fg.kind() == Color::Rgb
		      && red.at(0, 0).fg != grey.at(0, 0).fg,
		      "two icons of different colours compose to different colours");

		// And two icons of ONE colour that differ only in SHAPE. The
		// composer compared the halves of a cell by colour alone, so a
		// single-hued icon -- where every inked half reports the same colour
		// -- always took the "halves agree" branch and became one flat cell
		// whatever it looked like.
		//
		// Measured on fuzzypickles' three delivery marks, a ring, a tick and
		// a double tick: all three arrived as the same two blocks, and that
		// project's own header requires them to stay distinguishable to
		// someone who cannot tell one tick from two. The colour was never
		// the carrier of that difference; the coverage was.
		//
		// The fixture is one colour by construction, so a composer that
		// still reads only colour cannot pass it.
		// BOTH halves carry ink, and they differ only in HOW MUCH.
		//
		// The first version of this fixture inked one half and left the
		// other empty, which the one-sided branches already told apart --
		// so it passed against the unfixed code, and the sabotage harness
		// refused to redden it. That is the question worth asking of any
		// new check: what would still be true if the fix were reverted.
		auto shaped = [&](bool ink_low, CellBuffer &b) {
			const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
			QImage im(cw, ch, QImage::Format_ARGB32);
			im.fill(Qt::transparent);
			const int mid = ch / 2;
			for (int y = 0; y < ch; ++y) {
				const bool dense = ink_low ? (y >= mid) : (y < mid);
				// Every row carries some ink, so neither half is empty and
				// both report the same colour; only the density differs.
				const int span = dense ? cw : qMax(1, cw / 8);
				for (int x = 0; x < span; ++x)
					im.setPixelColor(x, y, QColor(220, 40, 40));
			}
			compose_halfblocks(b, im, QRect(0, 0, 1, 1), ground);
		};
		CellBuffer low(2, 1), high(2, 1);
		shaped(true, low);
		shaped(false, high);
		CHECK(low.at(0, 0).ch != high.at(0, 0).ch,
		      "and two one-colour icons differing only in shape do too");

		// ONE-SIDED ink, where a half is entirely empty rather than merely
		// thinner. That is a different branch -- one half's peak alpha
		// above the threshold and the other's below -- and coverage found
		// it unreached:
		// the fixture above was CHANGED to ink both halves (an earlier
		// version inked one, and passed against the unfixed engine), and
		// changing it left these two lines with nothing exercising them.
		//
		// A fixture rewritten to close one hole can open another, and only
		// counting the lines says which.
		auto sided = [&](bool ink_top, CellBuffer &b) {
			const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
			QImage im(cw, ch, QImage::Format_ARGB32);
			im.fill(Qt::transparent);
			for (int y = ink_top ? 0 : ch / 2;
			     y < (ink_top ? ch / 2 : ch); ++y)
				for (int x = 0; x < cw; ++x)
					im.setPixelColor(x, y, QColor(220, 40, 40));
			compose_halfblocks(b, im, QRect(0, 0, 1, 1), ground);
		};
		CellBuffer topped(2, 1), bottomed(2, 1);
		sided(true, topped);
		sided(false, bottomed);
		CHECK(topped.at(0, 0).ch == QStringLiteral("▀")
		      && bottomed.at(0, 0).ch == QStringLiteral("▄"),
		      "an icon inked on one side only draws that half");

		// AND A TRANSLUCENT WASH IS STILL A WASH, which is the property the
		// sampling change could most easily have moved and the one the
		// overlay path depends on. compose_halfblocks() has three tiers --
		// ink in both halves, ink in one, and translucent -- and which one
		// applies is chosen on the GREATEST alpha in the half rather than
		// on its mean, deliberately: a mean would read an icon's thin
		// stroke as a wash and tint the cell instead of marking it, and the
		// scrim an Overlay lays over text would then be the only thing that
		// still worked.
		//
		// A scrim must keep the glyph underneath and tint only the ground.
		// Swept rather than sampled at one alpha, because what is being
		// asserted is where the boundary IS: below it the text survives,
		// above it the image replaces it, and a tier chosen on the mean
		// would move that line for every image that is not a flat fill.
		{
			struct { int alpha; bool keeps_text; } steps[] = {
				{ 60, true }, { 110, true }, { 180, true }, { 230, false },
			};
			int wrong = 0;
			for (const auto &step : steps) {
				QImage wash(40, 40, QImage::Format_ARGB32);
				wash.fill(QColor(0, 0, 0, step.alpha));
				CellBuffer b(6, 3);
				b.text(0, 0, QStringLiteral("hello!"));
				compose_halfblocks(b, wash, QRect(0, 0, 4, 2), ground);
				const bool kept = b.at(1, 0).ch == QStringLiteral("e");
				const bool tinted = b.at(1, 0).bg.kind() != Color::Default;
				if (kept != step.keeps_text || !tinted) ++wrong;
			}
			CHECK(wrong == 0,
			      "a translucent wash tints the ground and leaves the glyph, "
			      "up to the alpha at which the image takes the cell");
		}

		// A THIN SHAPE, which is the case point sampling loses and the
		// reason the sampling here is an area mean. This read the single
		// pixel at the centre of each half cell, which stands for its
		// neighbours in a photograph and does not in an icon: the ink is a
		// two-pixel stroke and most of the half is transparent, so the
		// sample point lands in the gap beside it.
		//
		// Measured when the "too small to be a picture" rule moved here from
		// CellPaintEngine::drawPixmap(): a 16x16 tick, which a 10-pixel cell
		// covers in two, lost its LEFT cell entirely -- not faint, absent --
		// and a 16x16 status light lost its right one the same way. Nothing
		// in the suite could see it, because no fixture had yet put a thin
		// shape through a placement; the composer change reddened no check
		// at all.
		//
		// Asserted as a RELATIONSHIP: which cells hold ink is read off the
		// image here, and the composer has to have touched exactly those.
		// "Both cells are marked" would also be true of a composer that
		// marks every cell it is handed, which is what the transparent
		// control below exists to refuse.
		{
			const int cw = GridMetrics::cw();
			QImage tick(16, 16, QImage::Format_ARGB32);
			tick.fill(Qt::transparent);
			{
				QPainter p(&tick);
				QPen pen(QColor(0x30, 0x8c, 0xc6));
				pen.setWidth(2);
				p.setPen(pen);
				p.drawLine(3, 9, 6, 12);
				p.drawLine(6, 12, 12, 4);
			}
			const int cols = (16 + cw - 1) / cw;
			CellBuffer mark(cols + 1, 1);
			compose_halfblocks(mark, tick, QRect(0, 0, cols, 1), ground);
			int inked = 0, touched = 0;
			for (int cx = 0; cx < cols; ++cx) {
				bool any = false;
				const int x0 = cx * 16 / cols, x1 = (cx + 1) * 16 / cols;
				for (int x = x0; x < x1 && !any; ++x)
					for (int y = 0; y < 16; ++y)
						if (qAlpha(tick.pixel(x, y)) >= 40) { any = true; break; }
				if (any) ++inked;
				if (mark.at(cx, 0).ch != QStringLiteral(" ")) ++touched;
			}
			printf("info: a 16x16 tick is %d cell(s) wide, %d hold ink, %d "
			       "were marked\n", cols, inked, touched);
			CHECK(cols >= 2 && inked == cols && touched == inked,
			      "every cell of a thin mark that holds ink is marked, which "
			      "sampling one pixel a half could not promise");
		}

		// And nothing stands for nothing. A fully transparent image composed
		// a block that said a picture was there when none was -- which is the
		// same shape as the null image above, one step along.
		CellBuffer clear(2, 1);
		compose(QColor(0, 0, 0, 0), clear);
		// THE CELL, not the glyph. This read `ch` alone and could not see
		// what the transparency guard actually does: with that guard
		// disabled the translucent branch below it still runs, blending at
		// alpha 0 and writing the cell's own ground back as an Rgb value --
		// so `ch` stays a space and `bg` goes from Default to Rgb.
		// Measured: bg kind 0 clean, kind 2 with the guard gone, and this
		// check passed both times.
		//
		// Default versus Rgb is not a detail here: suite_widgets asserts
		// that a window leaves "no cell carrying a colour the theme never
		// named", and this is exactly such a cell.
		printf("info: a wholly transparent compose leaves ch='%s' and a bg of"
		       " kind %d\n", qPrintable(clear.at(0, 0).ch),
		       int(clear.at(0, 0).bg.kind()));
		CHECK(clear.at(0, 0).ch == QStringLiteral(" ")
		      && clear.at(0, 0).bg.kind() == Color::Default,
		      "and a wholly transparent one composes nothing at all");
	}


	// CROP_PLACEMENT AT ITS BOUNDARIES, as an invariant over a table rather
	// than as a value per case. Three pixel tiers PLACE at what this returns
	// -- kitty, sixel and iTerm2 -- so a `cells` rectangle outside the grid
	// is drawn outside the terminal and a `source` outside the image is
	// sampled off the end of the picture. Those two are the contract, and
	// nothing asserted them: the existing checks pin particular answers for
	// particular placements, which cannot catch a thirteenth case nobody
	// thought of.
	//
	// THE INVARIANT ALONE IS VACUOUS and the two controls are what stop it
	// passing. A function returning an empty rectangle for everything
	// satisfies "inside the grid" perfectly, so the cases are split: ten
	// that must come back EMPTY, and three that must come back with exactly
	// the cells and the source named below. Measured against the tree as it
	// stands rather than derived here, which is the same rule the sixel
	// blend constants are pinned under.
	{
		struct Case { const char *what; QRect cell_rect; QSize image, grid;
		              bool has_clip; QRect clip; QRect cells, source; };
		const Case cases[] = {
			{ "wholly right of the grid",  QRect(40, 0, 4, 2), QSize(40,38), QSize(20,10), false, QRect(), QRect(), QRect() },
			{ "wholly below the grid",     QRect(0, 40, 4, 2), QSize(40,38), QSize(20,10), false, QRect(), QRect(), QRect() },
			{ "wholly left of the grid",   QRect(-9, 0, 4, 2), QSize(40,38), QSize(20,10), false, QRect(), QRect(), QRect() },
			{ "zero width cell_rect",      QRect(2, 2, 0, 2),  QSize(40,38), QSize(20,10), false, QRect(), QRect(), QRect() },
			{ "zero height cell_rect",     QRect(2, 2, 4, 0),  QSize(40,38), QSize(20,10), false, QRect(), QRect(), QRect() },
			{ "a null image",              QRect(2, 2, 4, 2),  QSize(0,0),   QSize(20,10), false, QRect(), QRect(), QRect() },
			{ "a null grid",               QRect(2, 2, 4, 2),  QSize(40,38), QSize(0,0),   false, QRect(), QRect(), QRect() },
			{ "clip misses the placement", QRect(2, 2, 4, 2),  QSize(40,38), QSize(20,10), true, QRect(10,8,2,1), QRect(), QRect() },
			{ "clip is 0x0 inside it",     QRect(2, 2, 4, 2),  QSize(40,38), QSize(20,10), true, QRect(3,3,0,0),  QRect(), QRect() },
			{ "clip off the grid",         QRect(2, 2, 4, 2),  QSize(40,38), QSize(20,10), true, QRect(30,30,4,2), QRect(), QRect() },
			// And the three that must survive, which are the controls.
			{ "scrolled off the top-left", QRect(-3,-1, 6, 3), QSize(60,57), QSize(20,10), false, QRect(),
				QRect(0, 0, 3, 2), QRect(30, 19, 30, 38) },
			{ "bigger than the grid",      QRect(-2,-2,40,40), QSize(400,380), QSize(20,10), false, QRect(),
				QRect(0, 0, 20, 10), QRect(20, 19, 200, 95) },
			{ "clipped to one cell",       QRect(2, 2, 4, 2),  QSize(40,38), QSize(20,10), true, QRect(3,3,1,1),
				QRect(3, 3, 1, 1), QRect(10, 19, 10, 19) },
		};
		QStringList outside, wrong;
		int empty_seen = 0, placed_seen = 0;
		for (const Case &c : cases) {
			const CroppedPlacement p =
			    crop_placement(c.cell_rect, c.image, c.grid, c.has_clip, c.clip);
			const QRect bounds(0, 0, c.grid.width(), c.grid.height());
			const QRect pic(0, 0, c.image.width(), c.image.height());
			if (!p.cells.isEmpty() && !bounds.contains(p.cells))
				outside << QStringLiteral("%1 cells").arg(QLatin1String(c.what));
			if (!p.source.isEmpty() && !pic.contains(p.source))
				outside << QStringLiteral("%1 source").arg(QLatin1String(c.what));
			if (p.cells != c.cells || p.source != c.source)
				wrong << QStringLiteral("%1 gave %2,%3 %4x%5 from %6,%7 %8x%9")
				    .arg(QLatin1String(c.what)).arg(p.cells.x()).arg(p.cells.y())
				    .arg(p.cells.width()).arg(p.cells.height())
				    .arg(p.source.x()).arg(p.source.y())
				    .arg(p.source.width()).arg(p.source.height());
			if (c.cells.isEmpty()) ++empty_seen; else ++placed_seen;
		}
		printf("info: crop_placement over %d boundary case(s): %d must be"
		       " empty, %d must be placed; outside the grid or the image %d,"
		       " wrong %d\n", int(std::size(cases)), empty_seen, placed_seen,
		       int(outside.size()), int(wrong.size()));
		if (!outside.isEmpty())
			printf("      outside: %s\n", qPrintable(outside.join(QStringLiteral("; "))));
		if (!wrong.isEmpty())
			printf("      wrong: %s\n", qPrintable(wrong.join(QStringLiteral("; "))));
		CHECK(outside.isEmpty(),
		      "crop_placement never answers cells outside the grid or a"
		      " source outside the image, which is what the three pixel"
		      " tiers place and sample by");
		CHECK(wrong.isEmpty(),
		      "and each boundary case answers exactly what it should, which"
		      " is what stops the invariant above passing for a function"
		      " that returns nothing at all");
		CHECK(empty_seen == 10 && placed_seen == 3,
		      "and the table keeps both kinds, an all-empty table being the"
		      " shape that makes the first check vacuous");
	}

	// A TRANSPARENT PIXEL THROUGH THE SIXEL ENCODER, which nothing had fed
	// it. Branch coverage named two never-taken arms in the quantiser --
	// `if (qAlpha(line[x]) < 128) { idx[...] = -1; continue; }` and the
	// `v >= 0` test that skips the remap for such a pixel -- so the whole
	// transparency path was unexercised. The fixtures here use opaque
	// images on purpose, which 8.244's record explains: an uninitialised
	// QImage came out fully transparent once and made a check pass over a
	// blank screen, so they were made opaque and the alpha case went with
	// them.
	//
	// What P2=1 promises is written on SixelImage above: untouched is
	// transparent, not black. That is the assertion -- the decoder leaves a
	// pixel no band painted at alpha zero, so a half-transparent source must
	// come back half untouched.
	{
		QImage split(4, 6, QImage::Format_ARGB32);
		for (int y = 0; y < 6; ++y)
			for (int x = 0; x < 4; ++x)
				split.setPixel(x, y, x < 2 ? qRgba(255, 0, 0, 255)
				                           : qRgba(0, 0, 0, 0));
		const SixelImage out = decode_sixel(encode_sixel(split));
		// The control, and it is the half that matters: the same geometry
		// fully opaque must come back fully painted, so "nothing was
		// painted" cannot pass as "the transparent part was skipped".
		QImage solid(4, 6, QImage::Format_ARGB32);
		solid.fill(QColor(255, 0, 0, 255));
		const SixelImage all = decode_sixel(encode_sixel(solid));
		int untouched_split = 0, untouched_solid = 0;
		if (out.ok && all.ok)
			for (int y = 0; y < 6; ++y)
				for (int x = 0; x < 4; ++x) {
					if (qAlpha(out.at(x, y)) == 0) ++untouched_split;
					if (qAlpha(all.at(x, y)) == 0) ++untouched_solid;
				}
		printf("info: a half-transparent 4x6 sixel leaves %d of 24 pixels"
		       " untouched, the opaque one %d; the painted half reads"
		       " %06x\n", untouched_split, untouched_solid,
		       out.ok ? unsigned(out.at(0, 0) & 0xffffffu) : 0u);
		CHECK(all.ok && untouched_solid == 0,
		      "an opaque image paints every pixel of its sixel, which is the"
		      " control the transparency check needs");
		CHECK(out.ok && untouched_split == 12,
		      "while a half-transparent one leaves exactly its transparent"
		      " half unpainted, which is what P2=1 means -- untouched is"
		      " transparent rather than black");
		CHECK(out.ok && qAlpha(out.at(0, 0)) == 255
		      && qRed(out.at(0, 0)) > 200 && qGreen(out.at(0, 0)) < 60,
		      "and the opaque half still carries its own colour, so the"
		      " skipped pixels did not shift the palette under it");
	}

	// A NULL IMAGE THROUGH THE KITTY ENCODER. The chunker has an
	// empty-payload arm that branch coverage named as never taken, and
	// kitty_delete_all() -- the obvious candidate for a control with no data
	// -- is a hand-written literal that never goes near it. What DOES reach
	// it is a null image: sizeInBytes() is 0, so the payload is empty and
	// the arm emits a transmit control carrying nothing.
	//
	// Asserted as the sensible answer rather than as what it happens to do:
	// a=T with no payload is a transmission of no image, which a terminal
	// can only answer with an error, and this file's own record of kitty
	// error statuses is that an error is not success. Nothing should go out.
	{
		const QByteArray nothing = encode_kitty_image(31, QImage(), 0);
		printf("info: a null image encodes to %d byte(s): [%s]\n",
		       int(nothing.size()),
		       qPrintable(QString::fromLatin1(nothing).replace(
		           QStringLiteral("\033"), QStringLiteral("ESC"))));
		CHECK(nothing.isEmpty(),
		      "a null image puts nothing on the wire, rather than a kitty"
		      " transmit control with no image behind it");

		// The virtual transmitter reaches the same arm by a different
		// road -- QImage::save() refuses a null image, so the PNG is
		// empty rather than the raw bits being zero-length -- and it is
		// asserted separately because a caller that stopped going
		// through the shared chunker would keep the first check green.
		CHECK(encode_kitty_virtual(32, QImage(), 2, 1).isEmpty(),
		      "a null image puts nothing on the wire through the virtual"
		      " transmitter either, where the empty payload is a PNG"
		      " that was never written");
	}

	// THE GENERATED DIACRITIC TABLE, CHECKED AGAINST UNICODE RATHER THAN
	// AGAINST ITSELF. kitty_diacritics.h is generated and says so, names the
	// upstream file it came from, and records what its generator asserted:
	// 297 entries, index 0 is U+0305, indices 1 and 2 are U+030D and U+030E as
	// the specification's worked examples require, no duplicates, every value a
	// valid code point. Nothing re-asserted any of it afterwards -- the only
	// guard was a static_assert in graphics.cpp that the table is big enough to
	// index by a byte -- so a hand edit to a file whose first line says do not
	// edit it by hand, or a regeneration that read the wrong column, would pass
	// every gate in this tree. 8.592.
	//
	// THE DERIVATION IS THE CHECK, which is what makes this independent rather
	// than a restatement of the data. The header says the values are combining
	// class 230 marks, so Qt is asked -- its own Unicode tables, not ours --
	// whether each one still is. A round trip against a decoder written from the
	// same table would agree with itself and be wrong, which that header warns
	// about in as many words.
	//
	// Measured on both arms before being asserted, because Qt 5 and Qt 6 carry
	// different Unicode data and a check that holds on one is not a check: all
	// 297 are combining class 230 and category Mark_NonSpacing under 6.8.2 and
	// under 5.15.15 alike.
	{
		int ccc_wrong = 0, not_mark = 0, dupes = 0;
		QSet<char32_t> seen;
		for (int i = 0; i < Qtty::KITTY_DIACRITIC_COUNT; ++i) {
			const char32_t u = Qtty::KITTY_DIACRITICS[i];
			if (seen.contains(u)) ++dupes;
			seen.insert(u);
			if (QChar::combiningClass(u) != 230) ++ccc_wrong;
			if (QChar::category(u) != QChar::Mark_NonSpacing) ++not_mark;
		}
		printf("info: %d diacritic(s), %d unique, %d off class 230, %d not a"
		       " non-spacing mark\n", Qtty::KITTY_DIACRITIC_COUNT,
		       int(seen.size()), ccc_wrong, not_mark);
		CHECK(Qtty::KITTY_DIACRITIC_COUNT == 297 && dupes == 0
		          && int(seen.size()) == 297 && ccc_wrong == 0 && not_mark == 0,
		      "the generated diacritic table is 297 distinct combining class 230"
		      " non-spacing marks, asked of Unicode rather than of the table");
		// NO CHECK ON THE ORDER HERE, and the census is why rather than an
		// oversight. A first version asserted the three anchors and the
		// placeholder; sabotaging the order -- the first two entries swapped --
		// reddened EIGHT checks, seven of them already in this file: the
		// placeholder's own worked example, (1,0), (0,1), (1,1), a big id's
		// most-significant byte, a clipped placement, and the per-cell
		// encoding. They assert the exact cluster bytes for those cells, so
		// they pin indices 0 and 1 and the placeholder constant between them.
		// An eighth check saying it again is what 8.559 unwound, and the
		// check above is kept because its own sabotage reddens exactly one
		// thing -- itself. What remains uncovered is index 2 alone, one entry
		// of 297, and a regeneration that moved it would move its neighbours
		// into the seven.
	}

	// The rectangle in which two pictures differ, against one found by
	// looking at every pixel: three hundred random pairs, a few pixels apart.
	{
		QRandomGenerator rnd(20261216);
		int wrong = 0, differing = 0;
		for (int k = 0; k < 300; ++k) {
			const QSize s(1 + rnd.bounded(40), 1 + rnd.bounded(30));
			QImage a(s, QImage::Format_RGBA8888);
			a.fill(QColor(10, 20, 30));
			QImage b = a;
			QRect want;
			for (int n = rnd.bounded(4); n > 0; --n) {
				const QPoint at(rnd.bounded(s.width()), rnd.bounded(s.height()));
				b.setPixelColor(at, QColor(200, n, 0));
				want |= QRect(at, QSize(1, 1));
			}
			differing += !want.isNull();
			const QRect got = changed_rect(a, b);
			if (got.isEmpty() != want.isEmpty() || (!want.isEmpty() && got != want))
				++wrong;
		}
		CHECK(wrong == 0 && differing > 100,
		      "the changed rectangle of two pictures is the one a pixel by"
		      " pixel search finds");
	}

	// ---- a button with an icon and no words (8.832) ----
	{
		const auto shown = [&](const QIcon &icon, const QString &name,
		                       const QString &tip) {
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(20, 1));
			QToolButton b(&win);
			b.setIcon(icon);
			b.setAccessibleName(name);
			b.setToolTip(tip);
			b.setGeometry(0, 0, b.sizeHint().width(), GridMetrics::ch());
			win.show();
			QCoreApplication::processEvents();
			Qtty::CellBuffer f(20, 1);
			Qtty::render_once(win, f);
			return f.to_text().trimmed();
		};
		QPixmap own(16, 16);
		own.fill(Qt::red);
		const QIcon play = qApp->style()->standardIcon(QStyle::SP_MediaPlay);
		CHECK(shown(play, QStringLiteral("Play or pause"), QString())
		          == QStringLiteral("[\u25ba]"),
		      "a button showing one of Qt's own icons and no words has a mark"
		      " for it");
		CHECK(shown(QIcon(own), QStringLiteral("Sync"), QString())
		          == QStringLiteral("[Sync]"),
		      "and one showing the application's own has the name it gave for a"
		      " screen reader");
		CHECK(shown(play, QStringLiteral("Play or pause"), QStringLiteral("Start"))
		          == QStringLiteral("[Start]"),
		      "while a tool tip is still the words it is known by");
	}

	// ---- an item's picture keeps its shape (8.830) ----
	{
		const bool pictures = Qtty::pixel_surfaces();
		Qtty::set_pixel_surfaces(true);
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		// A delegate that keeps the size the view asked for, as one laying
		// out a grid of thumbnails does. Qt's own brings it down to the
		// icon's, and then the box and the picture are one size.
		const QSize asked(8 * cw, 4 * ch);
		struct Keeps : QStyledItemDelegate {
			QSize size;
			void initStyleOption(QStyleOptionViewItem *o,
			                     const QModelIndex &i) const override {
				QStyledItemDelegate::initStyleOption(o, i);
				o->decorationSize = size;
			}
		};
		struct CellKeeps : Qtty::CellItemDelegate {
			using CellItemDelegate::CellItemDelegate;
			QSize size;
			void initStyleOption(QStyleOptionViewItem *o,
			                     const QModelIndex &i) const override {
				Qtty::CellItemDelegate::initStyleOption(o, i);
				o->decorationSize = size;
			}
		};
		const auto placed = [&](bool delegate, const QSize &px) {
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			win.resize(GridMetrics::cells(30, 12));
			Keeps plain;
			plain.size = asked;
			CellKeeps ours;
			ours.size = asked;
			QListWidget list(&win);
			list.setFrameShape(QFrame::NoFrame);
			list.setGeometry(0, 0, 30 * cw, 12 * ch);
			list.setViewMode(QListView::IconMode);
			list.setIconSize(asked);
			list.setItemDelegate(delegate ? static_cast<QAbstractItemDelegate *>(&ours)
			                              : &plain);
			QPixmap pm(px);
			pm.fill(Qt::red);
			list.addItem(new QListWidgetItem(QIcon(pm), QStringLiteral("wide")));
			win.show();
			QCoreApplication::processEvents();
			Qtty::CellBuffer f(30, 12);
			QVector<Qtty::CellImage> images;
			Qtty::render_once(win, f, &images);
			return images.size() == 1 ? images.first().cell_rect : QRect();
		};
		for (const bool delegate : { false, true }) {
			const QRect full = placed(delegate, QSize(8 * cw, 4 * ch));
			const QRect wide = placed(delegate, QSize(8 * cw, 2 * ch));
			const QRect tall = placed(delegate, QSize(2 * cw, 4 * ch));
			CHECK(full.size() == QSize(8, 4) && wide.size() == QSize(8, 2)
			      && wide.top() == full.top() + 1 && tall.size() == QSize(2, 4)
			      && tall.left() == full.left() + 3,
			      delegate ? "and drawn by the delegate too"
			               : "an item's picture keeps its shape in the size the"
			                 " view asked for, centred");
		}
		Qtty::set_pixel_surfaces(pictures);
	}

	// ---- and so does what one window draws over its own picture (8.833) ----
	{
		const bool pictures = Qtty::pixel_surfaces();
		Qtty::set_pixel_surfaces(true);
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		struct Film : Qtty::PixelSurface {
			using PixelSurface::PixelSurface;
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				p.fillRect(rect(), Qt::red);
			}
		};
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(20, 6));
		auto *before = new QLabel(QStringLiteral("under"), &win);
		before->setGeometry(0, 4 * ch, 5 * cw, ch);
		auto *film = new Film(&win);
		film->setGeometry(0, 0, 20 * cw, 6 * ch);
		auto *holder = new QWidget(&win);      // over all of it, drawing nothing
		holder->setGeometry(0, 0, 20 * cw, 6 * ch);
		auto *caption = new QLabel(QStringLiteral("a cap"), holder);
		caption->setGeometry(4 * cw, 2 * ch, 5 * cw, ch);
		win.show();
		QCoreApplication::processEvents();
		const auto covered = [&] {
			Qtty::CellBuffer f(20, 6);
			QVector<Qtty::CellImage> images;
			Qtty::render_once(win, f, &images);
			QRegion r;
			for (const Qtty::CellImage &ci : std::as_const(images))
				r += ci.has_clip ? ci.clip & ci.cell_rect : ci.cell_rect;
			return r;
		};
		const QRegion all(0, 0, 20, 6);
		CHECK(covered() == all.subtracted(QRect(4, 2, 5, 1)),
		      "a caption over a picture in the same window is seen, the"
		      " transparent widget holding it hides nothing, and what the"
		      " picture was drawn over stays under it");
		caption->hide();
		QCoreApplication::processEvents();
		CHECK(covered() == all, "and the picture is whole without it");
		// A panel in the terminal's own ground: no cell of it looks drawn in
		// but those its word is in, and all of it is over the film.
		caption->setText(QStringLiteral("p"));
		caption->setAutoFillBackground(true);
		caption->setGeometry(2 * cw, 1 * ch, 9 * cw, 3 * ch);
		caption->show();
		QCoreApplication::processEvents();
		CHECK(covered() == all.subtracted(QRect(2, 1, 9, 3)),
		      "and a panel filled with the terminal's own ground covers it"
		      " whole and not only where its letters are");
		caption->hide();
		// A border on a tall picture, whose two sides are on every row of it.
		win.resize(GridMetrics::cells(20, 40));
		film->setGeometry(0, 0, 20 * cw, 40 * ch);
		QFrame border(&win);
		border.setFrameShape(QFrame::Box);
		border.setGeometry(0, 0, 20 * cw, 40 * ch);
		border.show();
		QCoreApplication::processEvents();
		Qtty::CellBuffer f(20, 40);
		QVector<Qtty::CellImage> images;
		Qtty::render_once(win, f, &images);
		QRegion seen;
		for (const Qtty::CellImage &ci : std::as_const(images))
			seen += ci.has_clip ? ci.clip & ci.cell_rect : ci.cell_rect;
		printf("info: a border on a picture of 20x40 cells leaves %d part(s)\n",
		       int(images.size()));
		CHECK(seen == QRegion(1, 1, 18, 38),
		      "and a border drawn on a tall picture takes the cells it is in and"
		      " not the picture");
		Qtty::set_pixel_surfaces(pictures);
	}

	// ---- a window over a picture hides it (8.829) ----
	//
	// A picture goes over the cells, so one in a window showed through a
	// menu or a dialog opened above it.
	{
		const bool pictures = Qtty::pixel_surfaces();
		Qtty::set_pixel_surfaces(true);
		struct Red : Qtty::PixelSurface {
			using PixelSurface::PixelSurface;
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				p.fillRect(rect(), Qt::red);
			}
		};
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(30, 12));
		auto *red = new Red(&win);
		red->setGeometry(0, 0, 30 * GridMetrics::cw(), 12 * GridMetrics::ch());
		win.show();
		QCoreApplication::processEvents();
		Qtty::InputRouter router(&win);
		Qtty::Compositor comp(&win, &router);
		// Which cells a frame's pictures are drawn on.
		const auto covered = [&](int *count = nullptr) {
			Qtty::CellBuffer f(30, 12);
			comp.compose(f);
			QRegion r;
			for (const Qtty::CellImage &ci : std::as_const(f.images))
				r += ci.has_clip ? ci.clip & ci.cell_rect : ci.cell_rect;
			if (count) *count = f.images.size();
			return r;
		};
		const QRegion all(0, 0, 30, 12);
		const QRegion alone = covered();
		QDialog box(&win);
		box.setAttribute(Qt::WA_DontShowOnScreen);
		box.setModal(true);
		auto *own = new Red(&box);
		own->setGeometry(0, 0, 2 * GridMetrics::cw(), GridMetrics::ch());
		box.setGeometry(QRect(GridMetrics::cells(5, 3).width(),
		                      GridMetrics::cells(5, 3).height(),
		                      10 * GridMetrics::cw(), 4 * GridMetrics::ch()));
		box.show();
		QCoreApplication::processEvents();
		int parts = 0;
		const QRegion under = covered(&parts);
		const QRect at(box.x() / GridMetrics::cw(), box.y() / GridMetrics::ch(), 10, 4);
		const QRegion want = all.subtracted(at.adjusted(-1, -1, 1, 1))
		                         .united(QRect(at.topLeft(), QSize(2, 1)));
		printf("info: a dialog at %d,%d over a picture leaves %d part(s)\n",
		       at.x(), at.y(), parts);
		CHECK(alone == all && under == want,
		      "a picture is not drawn over a dialog above it, nor over its"
		      " frame, while the dialog's own picture is");
		box.hide();
		QCoreApplication::processEvents();
		CHECK(covered() == all, "and is whole again once the dialog has gone");
		QMenu menu(&win);
		menu.addAction(QStringLiteral("Open"));
		menu.addAction(QStringLiteral("Close"));
		menu.popup(QPoint(3 * GridMetrics::cw(), 2 * GridMetrics::ch()));
		QCoreApplication::processEvents();
		(void)covered();
		const QRegion below = covered();
		const QRect m(menu.x() / GridMetrics::cw(), menu.y() / GridMetrics::ch(),
		              menu.width() / GridMetrics::cw(), menu.height() / GridMetrics::ch());
		CHECK(!m.isEmpty() && below == all.subtracted(m),
		      "nor over a menu");
		menu.hide();
		win.hide();
		QCoreApplication::processEvents();
		Qtty::set_pixel_surfaces(pictures);
	}

	// ---- RasterWidget: a painted picture on every terminal (8.803) ----
	{
		struct Terminal : Qtty::NullBackend {
			Qtty::Capabilities caps;
			Qtty::Capabilities capabilities() const override { return caps; }
		};
		struct Painted : Qtty::RasterWidget {
			std::function<void(QPainter &, QSize)> paint;
			void paintEvent(QPaintEvent *) override {
				QPainter p(this);
				if (paint) paint(p, size());
			}
		};
		const QByteArray term = qgetenv("TERM");
		const bool pictures = Qtty::pixel_surfaces();
		// One widget filling a window `cols` by `rows`, painted by `how` and
		// composed for a terminal of `depth` that shows no pictures.
		const auto draw = [&](Qtty::Capabilities::ColorDepth depth, int cols, int rows,
		                      std::function<void(QPainter &, QSize)> how,
		                      Qtty::RasterWidget::Tier tier = Qtty::RasterWidget::Tier::Auto,
		                      QVector<Qtty::CellImage> *placements = nullptr,
		                      Qtty::RasterWidget::Tier *drawn = nullptr) {
			Terminal t;
			t.caps.color = depth;
			Qtty::take_terminal(&t);
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			auto *r = new Painted;
			r->setParent(&win);
			r->paint = how;
			r->set_tier(tier);
			r->setGeometry(0, 0, cw * cols, ch * rows);
			win.resize(GridMetrics::cells(cols, rows));
			win.show();
			QCoreApplication::processEvents();
			Qtty::CellBuffer buf(cols, rows);
			QVector<Qtty::CellImage> local;
			Qtty::render_once(win, buf, placements ? placements : &local);
			if (drawn) *drawn = r->tier_drawn();
			Qtty::release_terminal(&t);
			return buf;
		};
		const auto halves = [](QColor top, QColor bottom) {
			return [=](QPainter &p, QSize s) {
				p.fillRect(QRect(0, 0, s.width(), s.height() / 2), top);
				p.fillRect(QRect(0, s.height() / 2, s.width(),
				                 s.height() - s.height() / 2), bottom);
			};
		};
		const auto sides = [](QColor left, QColor right) {
			return [=](QPainter &p, QSize s) {
				p.fillRect(QRect(0, 0, s.width() / 2, s.height()), left);
				p.fillRect(QRect(s.width() / 2, 0, s.width() - s.width() / 2,
				                 s.height()), right);
			};
		};
		using Tier = Qtty::RasterWidget::Tier;
		Qtty::set_pixel_surfaces(false);
		qputenv("TERM", "xterm-256color");

		Tier drawn = Tier::Auto;
		Qtty::CellBuffer b = draw(Qtty::Capabilities::Xterm256, 4, 1,
		                          halves(Qt::red, Qt::blue), Tier::Auto, nullptr, &drawn);
		const Qtty::Cell &hb = b.at(1, 0);
		CHECK(drawn == Tier::Halfblock && hb.ch == QString(QChar(0x2580))
		          && hb.fg == Qtty::Color::indexed(196)
		          && hb.bg == Qtty::Color::indexed(21),
		      "a raster widget on a 256-colour terminal with no pictures is"
		      " upper half blocks, the top half's colour over the bottom's");

		b = draw(Qtty::Capabilities::Ansi16, 1, 1, sides(Qt::red, Qt::green),
		         Tier::Quadrant);
		CHECK(b.at(0, 0).ch == QString(QChar(0x258C))
		          && b.at(0, 0).fg == Qtty::Color::indexed(9)
		          && b.at(0, 0).bg == Qtty::Color::indexed(10),
		      "quadrants put a cell's two colours where they are: red left,"
		      " green right is the left half block in red on green");

		b = draw(Qtty::Capabilities::Mono, 2, 1, sides(Qt::white, Qt::black),
		         Tier::Auto, nullptr, &drawn);
		CHECK(drawn == Tier::Braille && b.at(0, 0).ch == QString(QChar(0x28FF))
		          && b.at(1, 0).ch == QStringLiteral(" "),
		      "with no colour it is braille in the terminal's ink: every dot"
		      " where the picture is lit, none where it is dark");

		qputenv("TERM", "linux");
		b = draw(Qtty::Capabilities::Mono, 2, 1, sides(Qt::white, Qt::black),
		         Tier::Auto, nullptr, &drawn);
		CHECK(drawn == Tier::Shade && b.at(0, 0).ch == QString(QChar(0x2588)),
		      "on the Linux console, whose font has no braille, it is shades");
		b = draw(Qtty::Capabilities::Ansi16, 2, 1, sides(Qt::white, Qt::black),
		         Tier::Quadrant, nullptr, &drawn);
		CHECK(drawn == Tier::Halfblock,
		      "and quadrants asked for there step down to half blocks");

		qputenv("TERM", "vt100");
		b = draw(Qtty::Capabilities::Mono, 2, 1, sides(Qt::white, Qt::black),
		         Tier::Auto, nullptr, &drawn);
		CHECK(drawn == Tier::Ascii && b.at(0, 0).ch == QStringLiteral("@")
		          && b.at(1, 0).ch == QStringLiteral(" "),
		      "a terminal with nothing past ASCII and no colour gets a"
		      " brightness ramp");
		b = draw(Qtty::Capabilities::Ansi16, 2, 1, sides(Qt::red, Qt::blue),
		         Tier::Auto, nullptr, &drawn);
		CHECK(drawn == Tier::Shade && b.at(0, 0).ch == QStringLiteral(" ")
		          && b.at(0, 0).bg == Qtty::Color::indexed(9),
		      "and one with colour gets coloured spaces, which are ASCII");
		qputenv("TERM", "xterm-256color");

		const auto grey = [](QPainter &p, QSize s) {
			p.fillRect(QRect(QPoint(0, 0), s), QColor(0x60, 0x60, 0x60));
		};
		const auto kinds = [](const Qtty::CellBuffer &buf) {
			QSet<QString> seen;
			for (int y = 0; y < buf.rows(); ++y)
				for (int x = 0; x < buf.cols(); ++x) {
					const Qtty::Cell &c = buf.at(x, y);
					seen.insert(c.ch + QString::number(c.fg.index())
					            + QString::number(c.bg.index()));
				}
			return seen.size();
		};
		const int dithered = kinds(draw(Qtty::Capabilities::Ansi16, 8, 4, grey));
		qputenv("QTTY_RASTER_DITHER", "none");
		const int flat = kinds(draw(Qtty::Capabilities::Ansi16, 8, 4, grey));
		qunsetenv("QTTY_RASTER_DITHER");
		CHECK(dithered > 1 && flat == 1,
		      "at 16 colours a grey no colour matches is dithered between two,"
		      " and the user's QTTY_RASTER_DITHER=none leaves it flat");
		qputenv("QTTY_RASTER_DITHER", "diffusion");
		const int diffused = kinds(draw(Qtty::Capabilities::Ansi16, 8, 4, grey));
		const int braille_diffused = kinds(draw(Qtty::Capabilities::Mono, 8, 4, grey,
		                                        Tier::Braille));
		qunsetenv("QTTY_RASTER_DITHER");
		CHECK(diffused > 1 && braille_diffused > 1,
		      "and diffusion mixes it too, in colour and in braille's dots");

		qputenv("QTTY_RASTER_TIER", "ascii");
		b = draw(Qtty::Capabilities::Xterm256, 2, 1, sides(Qt::white, Qt::black),
		         Tier::Halfblock, nullptr, &drawn);
		qunsetenv("QTTY_RASTER_TIER");
		CHECK(drawn == Tier::Ascii,
		      "the user's QTTY_RASTER_TIER wins over the tier the program set");

		Qtty::set_pixel_surfaces(true);
		QVector<Qtty::CellImage> placed;
		draw(Qtty::Capabilities::TrueColor, 4, 2, halves(Qt::red, Qt::blue),
		     Tier::Auto, &placed, &drawn);
		CHECK(drawn == Tier::Picture && placed.size() == 1
		          && placed[0].cell_rect == QRect(0, 0, 4, 2),
		      "where the frame carries pictures it is one, over its cells");
		qputenv("QTTY_RASTER_PIXELS", "64");
		placed.clear();
		draw(Qtty::Capabilities::TrueColor, 4, 2, halves(Qt::red, Qt::blue),
		     Tier::Auto, &placed);
		qunsetenv("QTTY_RASTER_PIXELS");
		CHECK(placed.size() == 1
		          && placed[0].pixmap.width() * placed[0].pixmap.height() <= 64
		          && placed[0].drawn_px() == QSize(cw * 4, ch * 2),
		      "QTTY_RASTER_PIXELS sends a smaller picture, drawn at the"
		      " widget's size");
		Qtty::set_pixel_surfaces(false);

		{
			// The frame cap: a second frame inside the interval shows the first.
			Terminal t;
			t.caps.color = Qtty::Capabilities::Xterm256;
			Qtty::take_terminal(&t);
			qputenv("QTTY_RASTER_FPS", "1");
			QWidget win;
			win.setAttribute(Qt::WA_DontShowOnScreen);
			auto *r = new Painted;
			r->setParent(&win);
			r->paint = halves(Qt::red, Qt::red);
			r->setGeometry(0, 0, cw * 2, ch);
			win.resize(GridMetrics::cells(2, 1));
			win.show();
			QCoreApplication::processEvents();
			Qtty::CellBuffer first(2, 1), second(2, 1);
			Qtty::render_once(win, first);
			r->paint = halves(Qt::blue, Qt::blue);
			r->update();
			Qtty::render_once(win, second);
			qunsetenv("QTTY_RASTER_FPS");
			CHECK(first.at(0, 0) == second.at(0, 0)
			          && first.at(0, 0).bg == Qtty::Color::indexed(196),
			      "under QTTY_RASTER_FPS a frame inside the interval shows the"
			      " last one, and costs the link nothing");
			// And on the picture tier, where a re-harvest would upload the
			// new frame: the held one is placed again by its key.
			qputenv("QTTY_RASTER_FPS", "1");
			Qtty::set_pixel_surfaces(true);
			r->paint = halves(Qt::green, Qt::green);
			r->update();
			QVector<Qtty::CellImage> p1, p2;
			Qtty::CellBuffer third(2, 1), fourth(2, 1);
			// A fresh interval: the picture tier is a new tier.
			Qtty::render_once(win, third, &p1);
			r->paint = halves(Qt::blue, Qt::blue);
			r->update();
			Qtty::render_once(win, fourth, &p2);
			qunsetenv("QTTY_RASTER_FPS");
			Qtty::set_pixel_surfaces(false);
			CHECK(p1.size() == 1 && p2.size() == 1
			          && p1[0].identity() == p2[0].identity(),
			      "and a picture inside the interval is the last one placed"
			      " again, not the new frame uploaded");
			// RESIZED inside the interval, by a splitter or the terminal: the
			// last frame's cells are another shape's, and a larger one read
			// past their end.
			qputenv("QTTY_RASTER_FPS", "1");
			const auto fit = [&](int cols, int rows) {
				win.resize(GridMetrics::cells(cols, rows));
				r->setGeometry(0, 0, cw * cols, ch * rows);
			};
			fit(4, 2);
			r->paint = halves(Qt::red, Qt::blue);
			Qtty::CellBuffer wide(4, 2), narrow(2, 2), large(30, 10);
			Qtty::render_once(win, wide);
			fit(2, 2);
			Qtty::render_once(win, narrow);
			fit(30, 10);
			Qtty::render_once(win, large);
			CHECK(narrow.at(0, 0).bg == Qtty::Color::indexed(196)
			          && narrow.at(1, 1).bg == Qtty::Color::indexed(21)
			          && large.at(29, 0).bg == Qtty::Color::indexed(196)
			          && large.at(29, 9).bg == Qtty::Color::indexed(21),
			      "one resized inside the interval is drawn anew at its size");
			// Moved half out of its window, a picture is cut there at once.
			Qtty::set_pixel_surfaces(true);
			fit(4, 2);
			Qtty::render_once(win, wide, &p1);
			r->move(0, ch);
			Qtty::render_once(win, wide, &p2);
			CHECK(p1.size() == 1 && !p1[0].has_clip && p2.size() == 1
			          && p2[0].cell_rect == QRect(0, 1, 4, 2) && p2[0].has_clip
			          && p2[0].clip == QRect(0, 1, 4, 1),
			      "and a picture moved inside it is cut where its window ends");
			qunsetenv("QTTY_RASTER_FPS");
			Qtty::set_pixel_surfaces(false);
			Qtty::release_terminal(&t);
		}

		{
			// THE WINDOW ITSELF A SURFACE (root_paint.h): Qt will not render
			// a widget again from inside its own render, so one that was the
			// window harvested a transparent picture. An emulator's screen
			// opened as a window of its own is that case.
			Terminal t;
			t.caps.color = Qtty::Capabilities::Xterm256;
			Qtty::take_terminal(&t);
			qputenv("TERM", "xterm-256color");
			Painted top;
			top.setAttribute(Qt::WA_DontShowOnScreen);
			top.paint = halves(Qt::red, Qt::blue);
			top.resize(GridMetrics::cells(2, 1));
			top.show();
			QCoreApplication::processEvents();
			Qtty::CellBuffer tb(2, 1);
			Qtty::render_once(top, tb);
			CHECK(tb.at(0, 0).ch == QString(QChar(0x2580))
			          && tb.at(0, 0).fg == Qtty::Color::indexed(196),
			      "a raster widget that is the window itself is drawn, not"
			      " left blank");
			Qtty::set_pixel_surfaces(true);
			Painted pic;
			pic.setAttribute(Qt::WA_DontShowOnScreen);
			pic.paint = halves(Qt::red, Qt::red);
			pic.set_tier(Tier::Picture);
			pic.resize(GridMetrics::cells(2, 1));
			pic.show();
			QCoreApplication::processEvents();
			Qtty::CellBuffer pb(2, 1);
			QVector<Qtty::CellImage> placed;
			Qtty::render_once(pic, pb, &placed);
			CHECK(placed.size() == 1
			          && qRed(placed[0].pixmap.toImage().pixel(1, 1)) > 200,
			      "and a pixel surface that is the window is a picture of what"
			      " it painted, not a transparent one");
			// Painted at the capped size itself, not at the terminal's and
			// then brought down: one unit of the widget is half a pixel.
			// Two rows, so that half of an odd cell height is whole.
			pic.resize(GridMetrics::cells(2, 2));
			Qtty::CellBuffer pb2(2, 2);
			const QSize half(pic.width() / 2, pic.height() / 2);
			double painted_at = 0;
			pic.paint = [&](QPainter &p, QSize s) {
				painted_at = p.deviceTransform().m11();
				p.fillRect(QRect(QPoint(0, 0), s), Qt::red);
			};
			pic.set_max_picture_pixels(half.width() * half.height());
			placed.clear();
			Qtty::render_once(pic, pb2, &placed);
			CHECK(placed.size() == 1 && placed[0].pixmap.size() == half
			          && painted_at > 0.4 && painted_at < 0.6,
			      "and one under a pixel cap is painted at the size it is"
			      " sent, the window itself or not");
			Qtty::set_pixel_surfaces(false);
			Qtty::release_terminal(&t);
		}

		qputenv("TERM", term);
		if (term.isNull()) qunsetenv("TERM");
		Qtty::set_pixel_surfaces(pictures);
	}

	// ---- a button with a picture and no words ----------------------------
	//
	// Qt's imagecomposition example chooses its two images by such buttons,
	// 200 pixels square, and diagramscene its shapes; each was "[]".
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const bool pictures = Qtty::pixel_surfaces();
		Qtty::set_pixel_surfaces(true);
		QWidget win;
		win.setAttribute(Qt::WA_DontShowOnScreen);
		win.resize(GridMetrics::cells(40, 8));
		QPixmap red(6 * cw, 4 * ch);
		red.fill(Qt::red);
		QPixmap arrow(ch, ch);                 // black on nothing
		arrow.fill(Qt::transparent);
		QPainter(&arrow).fillRect(4, 4, 4, 8, Qt::black);
		auto *row = new QHBoxLayout(&win);
		auto *tool = new QToolButton(&win);
		tool->setIcon(red);
		tool->setIconSize(red.size());
		auto *push = new QPushButton(&win);
		push->setIcon(red.copy(0, 0, 6 * cw, 2 * ch));
		push->setIconSize(QSize(6 * cw, 2 * ch));
		auto *small = new QToolButton(&win);
		small->setIcon(arrow);
		auto *named = new QPushButton(&win);
		named->setIcon(red);
		named->setIconSize(red.size());
		named->setToolTip(QStringLiteral("Red"));
		for (QWidget *w : { static_cast<QWidget *>(tool),
		                    static_cast<QWidget *>(push),
		                    static_cast<QWidget *>(small),
		                    static_cast<QWidget *>(named) })
			row->addWidget(w, 0, Qt::AlignTop);
		row->addStretch();
		win.show();
		QCoreApplication::processEvents();
		CHECK(tool->sizeHint() == QSize(8 * cw, 4 * ch)
		      && push->sizeHint() == QSize(8 * cw, 2 * ch)
		      && small->sizeHint() == QSize(4 * cw, ch)
		      && named->sizeHint() == QSize(5 * cw, ch),
		      "a button with a picture and no words is as large as the"
		      " picture, and one with a tool tip as its words");
		Qtty::CellBuffer f(40, 8);
		QVector<Qtty::CellImage> images;
		Qtty::render_once(win, f, &images);
		const auto under = [&](const QWidget *w) {
			const QRect g(w->x() / cw, w->y() / ch, w->width() / cw,
			              w->height() / ch);
			for (const Qtty::CellImage &ci : std::as_const(images))
				if (ci.cell_rect == g.adjusted(1, 0, -1, 0)) return true;
			return false;
		};
		CHECK(images.size() == 3 && under(tool) && under(push)
		      && f.to_text().contains(QStringLiteral("<Red>"))
		      && f.to_text().contains(QLatin1Char('['))
		      && f.to_text().contains(QLatin1Char('<')),
		      "and shows it between its brackets");

		struct Terminal : Qtty::NullBackend {
			Qtty::Capabilities caps;
			Qtty::Capabilities capabilities() const override { return caps; }
		};
		Terminal t;
		t.caps.background_known = true;
		t.caps.background = Qt::black;
		Qtty::take_terminal(&t);
		images.clear();
		Qtty::render_once(win, f, &images);
		const QColor light = QGuiApplication::palette().color(QPalette::Button);
		int grounds = 0;
		for (const Qtty::CellImage &ci : std::as_const(images))
			if (ci.pixmap.toImage().pixelColor(0, 0) == light) ++grounds;
		CHECK(grounds == 1, "a black icon on a black terminal has the button's"
		      " colour behind it, and only that one");
		const auto listed = [&](bool delegate, const QPixmap &picture) {
			QListWidget list;
			list.setAttribute(Qt::WA_DontShowOnScreen);
			if (delegate) list.setItemDelegate(new Qtty::CellItemDelegate(&list));
			for (const char *name : { "one", "two", "three" })
				new QListWidgetItem(QIcon(picture), QLatin1String(name), &list);
			list.resize(GridMetrics::cells(20, 6));
			list.setCurrentRow(1);
			list.show();
			QCoreApplication::processEvents();
			images.clear();
			Qtty::CellBuffer b(20, 6);
			Qtty::render_once(list, b, &images);
			QString has;
			for (const Qtty::CellImage &ci : std::as_const(images))
				has += ci.pixmap.toImage().pixelColor(0, 0) == light
				    ? QLatin1Char('+') : QLatin1Char('-');
			return has;
		};
		CHECK(listed(false, arrow) == QStringLiteral("+-+"),
		      "and one in a list has it but for the row that is selected");
		CHECK(listed(true, arrow) == QStringLiteral("+-+"),
		      "as one drawn by the delegate has");
		// As a theme's disabled icon is: the same at under half its strength.
		QPixmap faint(arrow.size());
		faint.fill(Qt::transparent);
		{
			QPainter p(&faint);
			p.setOpacity(0.4);
			p.drawPixmap(0, 0, arrow);
		}
		CHECK(listed(false, faint) == QStringLiteral("+-+"),
		      "and a black icon that is half transparent has it too");
		Qtty::release_terminal(&t);
		Qtty::set_pixel_surfaces(pictures);
	}

	// ---- a picture clipped off the grid takes the rows its item has -------
	{
		const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
		const bool pictures = Qtty::pixel_surfaces();
		Qtty::set_pixel_surfaces(true);
		QPixmap red(4 * cw, 4 * ch);
		red.fill(Qt::red);
		int wrong = 0;
		for (int at = 0; at < ch; ++at) {
			Qtty::CellBuffer b(10, 8);
			Qtty::CellPaintDevice dev(b);
			QPainter p(&dev);
			// An item two rows high from pixel `at`, its picture taller.
			p.setClipRect(0, at, 10 * cw, 2 * ch);
			p.drawPixmap(0, at, red);
			p.end();
			const int top = qRound(at / double(ch));
			const QRect seen = dev.placements.isEmpty() ? QRect()
			    : dev.placements.first().clip & dev.placements.first().cell_rect;
			if (seen != QRect(0, top, 4, 2)) ++wrong;
		}
		CHECK(wrong == 0, "a picture cut off by its item is in as many rows as"
		      " the item, wherever in a row the item starts");
		Qtty::set_pixel_surfaces(pictures);
	}

	return fails;
}
