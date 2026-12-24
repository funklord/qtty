// src/graphics/graphics.cpp -- encoders, negotiation, rasterizer, halfblocks.
#include "qtty/graphics.h"
#include "kitty_diacritics.h"
#include <algorithm>
#include <cstring>
#include <utility>                               // std::as_const
#include <QBuffer>
#include <QCoreApplication>
#include <QHash>
#include <QUrl>
#include <QPixmap>
#include <QTextFragment>
#include <QTextCursor>
#include <QTextBlock>
#include "qtty/grid.h"
#include <QFontMetrics>
#include <QPainter>
#include <QBuffer>

namespace Qtty {

// ---- negotiation -----------------------------------------------------------
Capabilities::GraphicsMode detect_graphics_mode() {
	// Explicit override wins -- the contract with cooperating terminals
	// (doc/beerssh.md): the terminal exports QTTY_GRAPHICS naming the best
	// mode it implements. Also the testing hook.
	const QByteArray force = qgetenv("QTTY_GRAPHICS").toLower();
	if (!force.isEmpty()) {
		if (force == "none")        return Capabilities::NoGraphics;
		if (force == "halfblocks")  return Capabilities::Halfblocks;
		if (force == "sixel")       return Capabilities::Sixel;
		if (force == "iterm2")      return Capabilities::ITerm2;
		if (force == "kitty")       return Capabilities::Kitty;
		if (force == "kitty-alpha") return Capabilities::KittyAlpha;
	}
	const QByteArray term = qgetenv("TERM").toLower();
	const QByteArray prog = qgetenv("TERM_PROGRAM").toLower();

	// There was a beerssh special case here, assuming KittyAlpha from $TERM
	// alone -- "provisional until beerssh publishes its capability set". It is
	// removed, and the reason is worth keeping.
	//
	// This function is now only reached when the terminal answered NOTHING
	// (negotiate_graphics), so every branch in it is a guess. A guess that
	// says yes to kitty costs a screenful of escape sequences, and this one
	// said yes on behalf of a terminal that had just proved silent. It also
	// assumed ALPHA over text, which beerssh has never claimed and which the
	// protocol has no query for -- an unverified guess in the most expensive
	// direction available.
	//
	// It is unnecessary as well as unsafe: beerssh answers the kitty query
	// (measured, doc/beerssh.md), so the measured path decides and hands back
	// the tier without any of this. A silent beerssh now falls to half-blocks,
	// which is the safe direction and the honest one.
	if (!qgetenv("KITTY_WINDOW_ID").isEmpty() || term.contains("kitty")
	    || term.contains("ghostty"))
		return Capabilities::KittyAlpha;          // kitty protocol, alpha over text
	if (prog.contains("wezterm"))
		return Capabilities::Kitty;               // kitty protocol, no alpha-over-text
	if (prog.contains("iterm"))
		return Capabilities::ITerm2;
	if (term.contains("sixel") || term.contains("mlterm") || term.contains("foot")
	    || prog.contains("mintty"))
		return Capabilities::Sixel;
	return Capabilities::Halfblocks;              // every colour terminal
}

// ---- sixel -----------------------------------------------------------------
// Sixel states a colour as three PERCENTAGES, so two source pixels that
// round to the same triple are one colour on the wire whatever they were in
// the source. Collapsing to that scale first costs nothing -- it discards
// exactly the precision the format cannot carry. ROUNDED, so that a mean a
// hair under white is white: truncated it came out a step darker than the
// cells beside the picture.
static int percent(int v) { return (v * 100 + 127) / 255; }

static QRgb on_the_wire(QRgb v) {
	return qRgb(percent(qRed(v)), percent(qGreen(v)), percent(qBlue(v)));
}

namespace {

// A colour of the picture, or a few next to each other, and how many pixels
// have it.
struct Tone {
	int c[3];
	qint64 n;
};

Tone tone(QRgb v) { return {{qRed(v), qGreen(v), qBlue(v)}, 0}; }

// Some of the tones, `from` up to `to` in the order they are kept in.
struct Box {
	int from, to;
	int axis = 0;                 // the channel they differ most in
	double error = 0;             // squared, all pixels; 0 is not to be cut
};

// The registers a picture is sent in, by median cut: all its colours in one
// box, and the box with the most error cut in two until there are `most`, or
// until no box is wider than `width` in any channel. The cut is where it
// leaves the least error. Nothing here depends on a hash's order, so a picture
// always gives the same bytes. Returns the register of each tone.
class Registers {
public:
	Registers(const QVector<Tone> &tones, int most, int width)
	    : tones_(tones), width_(width), order_(tones.size()) {
		for (int i = 0; i < order_.size(); ++i) order_[i] = i;
		boxes_.reserve(most);
		boxes_.append(measured(0, order_.size()));
		while (boxes_.size() < most) {
			int worst = 0;
			for (int i = 1; i < boxes_.size(); ++i)
				if (boxes_[i].error > boxes_[worst].error) worst = i;
			if (boxes_[worst].error <= 0) break;
			const Box b = boxes_[worst];
			const int at = cut(b);
			boxes_[worst] = measured(b.from, at);
			boxes_.append(measured(at, b.to));
		}
	}

	int count() const { return boxes_.size(); }

	QVector<int> of_tones() const {
		QVector<int> of(tones_.size());
		for (int r = 0; r < boxes_.size(); ++r)
			for (int i = boxes_[r].from; i < boxes_[r].to; ++i)
				of[order_[i]] = r;
		return of;
	}

private:
	Box measured(int from, int to) const {
		int low[3] = {255, 255, 255}, high[3] = {0, 0, 0};
		double n = 0, sum[3] = {}, square[3] = {};
		for (int i = from; i < to; ++i) {
			const Tone &t = tones_[order_[i]];
			n += double(t.n);
			for (int k = 0; k < 3; ++k) {
				low[k] = qMin(low[k], t.c[k]);
				high[k] = qMax(high[k], t.c[k]);
				sum[k] += double(t.n) * t.c[k];
				square[k] += double(t.n) * t.c[k] * t.c[k];
			}
		}
		Box b{from, to};
		double most = -1;
		bool wide = false;
		for (int k = 0; k < 3; ++k) {
			wide = wide || high[k] - low[k] > width_;
			if (high[k] == low[k]) continue;
			const double e = square[k] - sum[k] * sum[k] / n;
			b.error += e;
			if (e > most) { most = e; b.axis = k; }
		}
		if (!wide) b.error = 0;
		return b;
	}

	// Puts the box's tones either side of its best cut, and says where the
	// second half begins.
	int cut(const Box &b) {
		double n[256] = {}, sum[256] = {}, all_n = 0, all = 0;
		int low = 255, high = 0;
		for (int i = b.from; i < b.to; ++i) {
			const Tone &t = tones_[order_[i]];
			const int v = t.c[b.axis];
			n[v] += double(t.n);
			sum[v] += double(t.n) * v;
			low = qMin(low, v);
			high = qMax(high, v);
		}
		for (int v = low; v <= high; ++v) { all_n += n[v]; all += sum[v]; }
		double left_n = 0, left = 0, best = -1;
		int last = low;                        // the highest of the first half
		for (int v = low; v < high; ++v) {
			left_n += n[v];
			left += sum[v];
			const double right_n = all_n - left_n, right = all - left;
			const double gain = left * left / left_n + right * right / right_n;
			if (gain > best) { best = gain; last = v; }
		}
		int *const o = order_.data();
		return int(std::stable_partition(o + b.from, o + b.to, [&](int i) {
			return tones_[i].c[b.axis] <= last;
		}) - o);
	}

	const QVector<Tone> &tones_;
	const int width_;
	QVector<int> order_;
	QVector<Box> boxes_;
};

} // namespace

// How far apart in a channel two colours sent as one may be, of 255. A
// terminal's own step is 2.55, so what is lost is about what the format
// loses anyway; at twice this a sky was in bands.
static const int kMergeWidth = 6;

QByteArray encode_sixel(const QImage &src) {
	const QImage img = src.convertToFormat(QImage::Format_ARGB32);
	const int w = img.width(), h = img.height();
	const auto row_of = [&img](int y) {
		return reinterpret_cast<const QRgb *>(img.constScanLine(y));
	};

	// Pass one: the image's own colours, on the wire's own scale, bounded by
	// the 256 registers sixel has.
	QVector<int> idx(w * h, -1);                  // -1 = transparent
	QVector<QRgb> reg;                            // PERCENT triples
	QVector<Tone> tones;
	QHash<QRgb, int> index;
	bool fits = true;
	QRgb last = 0;                                // a run is one lookup
	int last_reg = -1;
	for (int y = 0; y < h && fits; ++y) {
		const QRgb *line = row_of(y);
		for (int x = 0; x < w; ++x) {
			if (qAlpha(line[x]) < 128) continue;
			const QRgb colour = line[x] | 0xFF000000u;
			if (last_reg < 0 || colour != last) {
				const QRgb wire = on_the_wire(colour);
				const auto it = index.constFind(wire);
				if (it != index.constEnd()) {
					last_reg = *it;
				} else {
					if (reg.size() == 256) { fits = false; break; }
					last_reg = reg.size();
					index.insert(wire, last_reg);
					reg.append(wire);
					tones.append(tone(colour));
				}
				last = colour;
			}
			++tones[last_reg].n;
			idx[y * w + x] = last_reg;
		}
	}

	// THE IMAGE'S OWN COLOURS WHERE THEY FIT, unless shades nobody can tell
	// apart fill the registers. Antialiased text is that: some eighty greys,
	// each switch between two of them a register selected and a run ended, and
	// the frame half as large again for it. So near colours are sent as one
	// where that at least halves the registers. A gradient whose steps are
	// further apart than that keeps every one, and one with more colours than
	// registers has them shared out by what each picture needs.
	//
	// The xterm cube did both before, a palette sixel has no need of: a sky of
	// 43 colours came out in three bands up to 40 off, and a photograph in
	// patches of grey, olive and orange.
	const auto merge = [&](const QVector<int> &of, int count) {
		// Each register the mean of its pixels, from the pixels themselves:
		// a tone may stand for several colours.
		struct Sum { qint64 r = 0, g = 0, b = 0, n = 0; };
		QVector<Sum> sums(count);
		for (int y = 0; y < h; ++y) {
			const QRgb *line = row_of(y);
			for (int x = 0; x < w; ++x) {
				int &v = idx[y * w + x];
				if (v < 0) continue;
				v = of[v];
				Sum &s = sums[v];
				s.r += qRed(line[x]);
				s.g += qGreen(line[x]);
				s.b += qBlue(line[x]);
				++s.n;
			}
		}
		reg.clear();
		for (const Sum &s : sums)
			reg.append(on_the_wire(qRgb(int((s.r + s.n / 2) / s.n),
			                            int((s.g + s.n / 2) / s.n),
			                            int((s.b + s.n / 2) / s.n))));
	};
	if (fits) {
		const Registers near(tones, 256, kMergeWidth);
		if (near.count() * 2 <= reg.size()) merge(near.of_tones(), near.count());
	} else {
		// Four levels of a channel to a tone: 262144 of them, found by index
		// rather than by hashing. That is about the step the format has.
		const auto place = [](QRgb v) {
			return (qRed(v) >> 2) << 12 | (qGreen(v) >> 2) << 6 | qBlue(v) >> 2;
		};
		QVector<int> tone_of(1 << 18, -1);
		tones.clear();
		for (int y = 0; y < h; ++y) {
			const QRgb *line = row_of(y);
			for (int x = 0; x < w; ++x) {
				if (qAlpha(line[x]) < 128) { idx[y * w + x] = -1; continue; }
				int &t = tone_of[place(line[x])];
				if (t < 0) {
					t = tones.size();
					tones.append(tone(line[x] & 0xfffcfcfcu));
				}
				++tones[t].n;
				idx[y * w + x] = t;
			}
		}
		const Registers shared(tones, 256, kMergeWidth);
		merge(shared.of_tones(), shared.count());
	}

	QByteArray out = "\033P0;1;0q";               // P2=1: untouched -> transparent
	out += "\"1;1;" + QByteArray::number(w) + ';' + QByteArray::number(h);

	for (int c = 0; c < reg.size(); ++c)
		out += '#' + QByteArray::number(c) + ";2;"
		     + QByteArray::number(qRed(reg[c]))   + ';'
		     + QByteArray::number(qGreen(reg[c])) + ';'
		     + QByteArray::number(qBlue(reg[c]));

	// A band's sixels, a row of them to a register, made in ONE pass over its
	// pixels. Looking for each register in turn read the band once for every
	// colour in the picture, which was most of the time a photograph took.
	QVector<uchar> bits(reg.size() * w, 0);
	QVector<int> end(reg.size(), 0);              // past the last column inked
	QVector<int> present;
	const int *const at = idx.constData();
	uchar *const ink = bits.data();
	int *const ends = end.data();
	for (int band = 0; band < h; band += 6) {
		present.clear();
		for (int y = band; y < qMin(band + 6, h); ++y)
			for (int x = 0; x < w; ++x) {
				const int c = at[y * w + x];
				if (c < 0) continue;
				if (!ends[c]) present.append(c);
				ends[c] = qMax(ends[c], x + 1);
				ink[c * w + x] |= uchar(1 << (y - band));
			}
		std::sort(present.begin(), present.end());
		bool first_color = true;
		for (const int c : std::as_const(present)) {
			if (!first_color) out += '$';          // carriage return within band
			first_color = false;
			// APPENDED rather than concatenated. `'#' + QByteArray::number(c)`
			// builds a temporary to hold the sum and then copies it into
			// `out`; the run form below built two, one per `+`. Appending in
			// place emits the same bytes in the same order and allocates only
			// what number() itself needs.
			//
			// It is the run form that matters: a vgdb backtrace of the suite
			// under valgrind, taken while it sat in this function, was inside
			// malloc under QByteArray::number called from this lambda. A
			// frame of antialiased text is thousands of short runs, so this
			// is the hot line rather than the register header above it.
			out += '#';
			out += QByteArray::number(c);
			int run_char = -1, run_len = 0;
			auto flush = [&] {
				if (run_len <= 0) return;
				if (run_len > 3) {
					out += '!';
					out += QByteArray::number(run_len);
					out += char(run_char);
				} else {
					for (int i = 0; i < run_len; ++i) out += char(run_char);
				}
			};
			uchar *const row = ink + c * w;
			for (int x = 0; x < ends[c]; ++x) {
				const int ch = 63 + row[x];       // '?' + bits
				row[x] = 0;
				if (ch == run_char) ++run_len;
				else { flush(); run_char = ch; run_len = 1; }
			}
			flush();
			ends[c] = 0;
		}
		out += '-';                               // next band
	}
	out += "\033\\";
	return out;
}

// ---- kitty -----------------------------------------------------------------
// `more` is what every chunk after the first says beside its m=. Nothing for a
// picture, whose later chunks may carry nothing else; for a frame edit see
// encode_kitty_frame_edit().
static QByteArray kitty_chunks(const QByteArray &ctrl, const QByteArray &payload,
                               const QByteArray &more = QByteArray()) {
	QByteArray out;
	const int N = 4096;
	for (int off = 0; off < payload.size(); off += N) {
		const bool last = off + N >= payload.size();
		out += "\033_G";
		if (off == 0) out += ctrl + (payload.size() > N ? ",m=1" : "");
		else out += more + "m=" + (last ? "0" : "1");
		out += ';';
		out += payload.mid(off, N);
		out += "\033\\";
	}
	// AN EMPTY PAYLOAD IS NOT A CONTROL-ONLY ESCAPE. This arm used to emit
	// the control anyway, which looks like a sensible fallback and is wrong
	// for every caller this chunker has: all three are a=T transmits, and a
	// transmit with no data behind it transmits nothing. Measured -- a null
	// image came out as a 31-byte "a=T,f=32,q=2,i=31,s=0,v=0" with no
	// payload, a declaration of a zero-by-zero image that a terminal can
	// only answer with an error, against an id the sender then believes it
	// has uploaded.
	//
	// The escapes that genuinely carry no payload are their callers' own
	// literals -- kitty_delete_all() is the one here -- and they do not come
	// through a chunker, which is why nothing ever reached this arm on
	// purpose. Branch coverage named it never-taken; it was never-taken by
	// anything that wanted it and reachable only by the case it got wrong.
	if (payload.isEmpty()) return {};
	return out;
}

// An RGBA image's pixels as a kitty payload, base64, and zlib-compressed
// when asked -- adding the o=z that says so to `ctrl`. qCompress() writes a
// four-byte length before the zlib stream, which kitty does not expect, so
// it is cut off.
//
// `level` is zlib's. A picture uploaded to be kept is worth 6; a frame edit
// is replaced by the next one, and 3 took a third to a half of the time for
// 1.05 to 1.8 times the bytes (8.822).
static QByteArray kitty_pixels(const QImage &img, bool zlib, QByteArray &ctrl,
                               int level = 6,
                               const QByteArray &shared = QByteArray()) {
	if (!shared.isEmpty()) {
		ctrl += ",t=s,S=" + QByteArray::number(qint64(img.sizeInBytes()));
		return shared.toBase64();
	}
	const QByteArray raw(reinterpret_cast<const char *>(img.constBits()),
	                     int(img.sizeInBytes()));
	if (!zlib || raw.isEmpty()) return raw.toBase64();
	ctrl += ",o=z";
	return qCompress(raw, level).mid(4).toBase64();
}

// c= and r=, or nothing: the extent in cells a picture is stretched over.
static QByteArray kitty_span(const QSize &cells) {
	if (!cells.isValid() || cells.isEmpty()) return QByteArray();
	return ",c=" + QByteArray::number(cells.width())
	     + ",r=" + QByteArray::number(cells.height());
}

QByteArray encode_kitty_image(quint32 id, const QImage &src, int z, bool zlib,
                              bool answered, const QSize &cells, bool show,
                              const QByteArray &shared) {
	const QImage img = src.convertToFormat(QImage::Format_RGBA8888);
	QByteArray ctrl = QByteArray(show ? "a=T" : "a=t")
	    + (answered ? ",f=32,C=1" : ",f=32,q=2,C=1")
	    + ",i=" + QByteArray::number(id)
	    + ",s=" + QByteArray::number(img.width())
	    + ",v=" + QByteArray::number(img.height());
	if (z) ctrl += ",z=" + QByteArray::number(z);
	ctrl += kitty_span(cells);
	const QByteArray payload = kitty_pixels(img, zlib, ctrl, 6, shared);
	return kitty_chunks(ctrl, payload);
}

QByteArray encode_kitty_frame_edit(quint32 id, const QImage &part, QPoint at,
                                   bool zlib, bool answered,
                                   const QByteArray &shared) {
	const QImage img = part.convertToFormat(QImage::Format_RGBA8888);
	QByteArray ctrl = QByteArray(answered ? "a=f,r=1,X=1,f=32" : "a=f,r=1,X=1,f=32,q=2")
	    + ",i=" + QByteArray::number(id)
	    + ",x=" + QByteArray::number(at.x())
	    + ",y=" + QByteArray::number(at.y())
	    + ",s=" + QByteArray::number(img.width())
	    + ",v=" + QByteArray::number(img.height());
	const QByteArray payload = kitty_pixels(img, zlib, ctrl, 3, shared);
	// WHAT IT EDITS, SAID AGAIN IN EVERY CHUNK. Kitty reads one without a=f as
	// more of an upload, and then the whole picture was replaced by the part
	// that had changed: every video and game over ssh, where a change is more
	// than one chunk. With a=f alone it edited nothing, and without the id its
	// answer never came, which is what a sender paces itself by (kitty 0.41.1).
	return kitty_chunks(ctrl, payload,
	                    "a=f,r=1,X=1," + QByteArray(answered ? "" : "q=2,")
	                    + "i=" + QByteArray::number(id) + ",");
}

QRect changed_rect(const QImage &a0, const QImage &b0) {
	if (a0.size() != b0.size() || a0.isNull())
		return QRect(QPoint(0, 0), b0.size());
	const QImage a = a0.convertToFormat(QImage::Format_RGBA8888);
	const QImage b = b0.convertToFormat(QImage::Format_RGBA8888);
	// Whole rows first, and only the part of a row outside what has changed
	// already: this runs over every pixel of every frame of a game, and
	// comparing them one by one was a fifth of all the work of showing one
	// (8.825, callgrind on example/raster at 1600x1000).
	const int w = a.width(), h = a.height();
	const size_t row = size_t(w) * sizeof(quint32);
	int x0 = w, x1 = -1, y0 = h, y1 = -1;
	for (int y = 0; y < h; ++y) {
		const quint32 *pa = reinterpret_cast<const quint32 *>(a.constScanLine(y));
		const quint32 *pb = reinterpret_cast<const quint32 *>(b.constScanLine(y));
		if (std::memcmp(pa, pb, row) == 0) continue;
		int l = 0;
		while (l < x0 && pa[l] == pb[l]) ++l;
		int r = w - 1;
		while (r > x1 && pa[r] == pb[r]) --r;
		x0 = qMin(x0, l);
		x1 = qMax(x1, r);
		if (y0 > y) y0 = y;
		y1 = y;
	}
	if (x1 < 0) return QRect();
	return QRect(QPoint(x0, y0), QPoint(x1, y1));
}

QByteArray kitty_place(quint32 id, int z, const QRect &source,
                       const QSize &cells) {
	QByteArray ctrl = "a=p,q=2,C=1,i=" + QByteArray::number(id);
	// x/y/w/h select a rectangle of the stored image. Emitted only when the
	// placement is actually cropped, so an ordinary re-place stays the ~30
	// bytes section 16.3 measured.
	if (!source.isNull() && !source.isEmpty())
		ctrl += ",x=" + QByteArray::number(source.x())
		      + ",y=" + QByteArray::number(source.y())
		      + ",w=" + QByteArray::number(source.width())
		      + ",h=" + QByteArray::number(source.height());
	if (z) ctrl += ",z=" + QByteArray::number(z);
	ctrl += kitty_span(cells);
	return "\033_G" + ctrl + ";\033\\";
}

CroppedPlacement crop_placement(const QRect &cell_rect, QSize image, QSize grid,
                                bool has_clip, const QRect &clip) {
	// THE CLIP NARROWS `visible` RATHER THAN BEING APPLIED AFTERWARDS, so
	// everything below -- the empty test, the whole-image shortcut, the edge
	// mapping -- works on one rectangle. Applying it to the result instead
	// would have to redo the pixel mapping for the second intersection, and
	// two places deriving one source rectangle is how the two elide
	// implementations came to disagree.
	QRect visible = cell_rect.intersected(QRect(QPoint(0, 0), grid));
	if (has_clip) visible = visible.intersected(clip);
	if (visible.isEmpty() || cell_rect.isEmpty() || image.isEmpty())
		return {QRect(), QRect()};
	if (visible == cell_rect)
		return {cell_rect, QRect(QPoint(0, 0), image)};

	// The image spans cell_rect, so a cell maps to a fixed block of pixels.
	// Derived from the image and the rect rather than from GridMetrics: an
	// image placed into N cells is N cells wide whatever the cell size is,
	// and taking the ratio here keeps this function testable without a
	// configured grid.
	// Map each cell EDGE to a pixel, rather than multiplying a per-cell
	// pixel size. The per-cell form divided pixels by cells first, so an
	// image with fewer source pixels than the cells it is stretched over got
	// a cell size of ZERO, an empty source rectangle, and a return all three
	// transmitters read as "wholly off screen".
	//
	// Measured: a 7x3 pixel image over 8x3 cells is drawn while it sits
	// wholly on the grid -- the uncropped path returns early and never
	// divides -- and vanishes the moment one cell leaves it. Not cropped
	// wrong; absent, and indistinguishable from a placement that really is
	// off screen.
	//
	// Mapping edges keeps the remainder in one place instead of multiplying
	// it by the cell count, so it also answers the question the clamp below
	// was covering for.
	const auto px_x = [&](int cell) {
		return int(qint64(cell - cell_rect.left()) * image.width()
		           / cell_rect.width());
	};
	const auto px_y = [&](int cell) {
		return int(qint64(cell - cell_rect.top()) * image.height()
		           / cell_rect.height());
	};
	const int x0 = px_x(visible.left()), y0 = px_y(visible.top());
	// At least one pixel per axis. An image narrower in pixels than the span
	// of cells it covers can still map two adjacent cell edges to the same
	// pixel, and a zero-width source is the very thing this is fixing --
	// one pixel stretched over a cell is what the terminal is being asked
	// for, and is what the uncropped path already does.
	QRect source(x0, y0,
	             qMax(1, px_x(visible.right() + 1) - x0),
	             qMax(1, px_y(visible.bottom() + 1) - y0));
	// The last visible cell can still ask for a pixel past the edge. Clamp
	// rather than round, because asking a terminal for a source rectangle
	// outside the image is a protocol error on kitty and a crash risk in
	// QImage::copy.
	source = source.intersected(QRect(QPoint(0, 0), image));
	if (source.isEmpty()) return {QRect(), QRect()};
	return {visible, source};
}

QByteArray encode_kitty_tile(quint32 id, quint32 placement, const QImage &src,
                             bool zlib) {
	const QImage img = src.convertToFormat(QImage::Format_RGBA8888);
	QByteArray ctrl = "a=T,f=32,q=2,C=1"
	    ",i=" + QByteArray::number(id)
	    + ",p=" + QByteArray::number(placement)
	    + ",s=" + QByteArray::number(img.width())
	    + ",v=" + QByteArray::number(img.height());
	const QByteArray payload = kitty_pixels(img, zlib, ctrl);
	return kitty_chunks(ctrl, payload);
}

QVector<QRect> dirty_tiles(const QRegion &damage, const QSize &grid, int tile) {
	QVector<QRect> out;
	if (tile <= 0 || grid.isEmpty() || damage.isEmpty()) return out;
	const int cols = (grid.width() + tile - 1) / tile;
	const int rows = (grid.height() + tile - 1) / tile;
	for (int ty = 0; ty < rows; ++ty)
		for (int tx = 0; tx < cols; ++tx) {
			const QRect t = QRect(tx * tile, ty * tile, tile, tile)
			                    .intersected(QRect(QPoint(0, 0), grid));
			if (!t.isEmpty() && damage.intersects(t)) out.append(t);
		}
	return out;
}

QByteArray kitty_delete_all() { return "\033_Ga=d,d=a,q=2;\033\\"; }

// ---- iTerm2 ----------------------------------------------------------------
QByteArray encode_iterm2(const QImage &img, int w_cells, int h_cells) {
	QByteArray png;
	QBuffer buf(&png);
	buf.open(QIODevice::WriteOnly);
	img.save(&buf, "PNG");
	return "\033]1337;File=inline=1;width=" + QByteArray::number(w_cells)
	     + ";height=" + QByteArray::number(h_cells)
	     + ";preserveAspectRatio=0:" + png.toBase64() + "\a";
}

// ---- rasterizer ------------------------------------------------------------
static QRgb blend(QRgb over, int a, QRgb under);          // halfblock fallback

// Attr::Dim, drawn rather than dropped, and the rule is this function's own
// rather than something Qt handed it -- which is why it is written down here
// and not just applied.
//
// There is no font property for faint. ECMA-48 calls SGR 2 "faint, decreased
// intensity" and terminals implement it by drawing the glyph in a dimmer
// FOREGROUND, so honouring it is a colour operation and the only question was
// which one. Three were available and two were rejected:
//
//   * Scale the foreground toward BLACK. This is what a naive implementation
//     does and it is wrong in a way that only half of terminals ever see: it
//     is defined against black rather than against the ground, so it means
//     opposite things in the two schemes. On a dark ground it walks the glyph
//     toward the background and does look faint; on a LIGHT one black is the
//     far end of the range, so "dim" text comes out DARKER than ordinary text
//     -- stronger, not fainter, which is the attribute rendered backwards.
//     Half of terminals are each, so an effect that only works in one scheme
//     is not an effect.
//
//   * An alpha on the pen. It composites correctly here and is not wrong:
//     dst is ARGB32_Premultiplied, the painter is in the default SourceOver
//     mode, and the cell's ground has just been laid down, so an alpha glyph
//     lands on very nearly the colour the blend below computes. What it
//     cannot do is be CHECKED. The blend is a value that exists before
//     anything is drawn, so it can be put to has_minimum_contrast() and
//     walked back when it fails; an alpha result exists only after
//     compositing, and by then there is no colour to test and nothing to walk
//     back. The floor is the whole reason this is safe on a theme nobody here
//     has seen, so an option that forecloses it loses on that alone. It is
//     also a function of the PIXELS rather than of the cell: the ground is
//     filled only when it differs from the default, so what an alpha glyph
//     lands on is whatever the region fill left rather than anything this
//     cell said, and the same cell would rasterise differently depending on
//     what had been drawn there before.
//
//   * Blend the foreground toward THIS CELL'S OWN background, which is what a
//     terminal actually produces and what is done. The ground is right here
//     -- bg is resolved a few lines above, after the Reverse swap -- so the
//     effect is defined against the thing the glyph is standing on and means
//     the same in either scheme: half as far from the ground is half as far
//     whether the ground is #101418 or #ffffff.
//
// HALF the distance, because the fraction is what a reader perceives and half
// is unmistakably fainter while nowhere near the edge: section 8.59 measured
// this path's own default pair and found blends up to 70% still clearing the
// floor and 80% not, so 50% leaves the clamp below as a guard rather than as
// the rule. No tunable, and deliberately: an amount an application can set is
// an amount somebody sets to zero.
//
// And then walked back until the pair clears has_minimum_contrast(), the
// section 6 floor this library already enforces on every theme it is given.
// A fixed fraction is safe on the default ground and cannot be safe on all of
// them -- a cell carrying a theme colour has its own, and a pair that starts
// close to the floor has no half to give. So the fraction is a ceiling on how
// faint this gets and the floor decides the rest, which is the shape
// harmonization.md records beerssh's ensure_contrast using.
//
// The walk is written as a walk rather than as arithmetic on purpose. Solving
// for the fraction would need luminance() to be linear in the channels, which
// it is today and is not this function's to depend on; stepping and asking
// the library's own predicate stays right if that formula is ever made
// gamma-correct.
//
// A pair that ALREADY fails the floor gets no dimming at all. That is the
// deliberate end of the walk rather than a gap in it: dimming an illegible
// cell makes it worse, and the contrast fault is the theme's to fix, so the
// worst this can do to a cell is leave it exactly as it was.
static QRgb dim_toward_ground(QRgb fg, QRgb bg) {
	for (int n = 8; n > 0; --n) {                     // sixteenths, 8/16 = half
		const QRgb faint = blend(fg, 255 - n * 255 / 16, bg);
		if (has_minimum_contrast(Color::rgb(faint), Color::rgb(bg)))
			return faint;
	}
	return fg;
}

// The rule the three compositing sites share, written once. The header says
// why the two halves abstain differently: compositing wants one colour and a
// background alone answers it, while a Color::Default cell is a background
// AND the ink on it, and is only legible as a pair.
TerminalGround TerminalGround::from(const Capabilities &caps) {
	TerminalGround g;
	if (caps.background_known) g.composite_under = caps.background.rgb();
	if (caps.background_known && caps.foreground_known) {
		g.default_bg = caps.background.rgb();
		g.default_fg = caps.foreground.rgb();
	}
	return g;
}

// What a cell's colour is in PIXELS, for the three sites in this file that
// have to paint one -- two in rasterize_into() and one in
// compose_halfblocks(). It exists because all three asked
// `kind() == Color::Rgb` and handed everything else the fallback, which is
// right for Color::Default and wrong for Color::Indexed: an index is a colour
// the cell STATED, and the fallback is for a cell that stated none.
//
// What that cost is this file's recurring fault, two tiers disagreeing about
// one frame. append_color() writes ESC[38;5;<n>m for an Indexed colour, so
// the terminal paints the index itself and text is right; the pixels came out
// as the default ink, and an indexed BACKGROUND came out unpainted, the fill
// below being skipped when bg equals the default. An application is what
// meets it -- Color::indexed() is a public constexpr constructor and
// CellTheme's fields are public -- since nothing in src/ writes an Indexed
// colour into a cell: quantise() produces them and its output is consumed
// inside sgr_sequence() and contrast_violations() without ever being written
// back. section 8.255.
//
// `fallback` is the CALLER'S, and deliberately so: the two callers want
// different ones and section 8.250 is the reason. compose_halfblocks() wants
// composite_under, which the background alone answers because compositing
// alpha is a one-colour question; rasterize_into() wants default_bg or
// default_fg, which abstain as a pair because a real background under a
// guessed foreground is the one combination that can come out unreadable.
// This function does not choose between them and must not learn to. What it
// decides is whether a fallback is wanted AT ALL -- a third question, and for
// an Indexed cell the answer is no.
//
// A switch over every enumerator with no `default:` label, so that a fourth
// Color::Kind is a -Wswitch warning against this build's own -Wall rather
// than a silent collapse into the fallback -- which is exactly how Indexed
// came to be here. The trailing return is for the compiler's flow analysis
// and is unreachable; Color::luminance() switches the same way, for the same
// reason.
//
// xterm256_rgb() is called rather than a table copied, and that decides the
// low sixteen as well. 16..255 are a formula every terminal agrees on; 0..15
// are the user's own scheme, and that function already consults the OSC 4
// reply set_terminal_palette() holds. So the terminal's palette needs no
// plumbing to reach this file and must not be given any: a second route from
// caps_.palette16 into here would be a second copy of one choice, and two
// copies of a choice drift. It is also the only answer that CLOSES the
// disagreement rather than moving it -- the text tier paints the red the user
// configured, so the pixels must too. Where the terminal was never asked the
// xterm table stands, which is what every other consumer of an index in this
// tree already assumes.
static QRgb rgb_for(const Color &c, QRgb fallback) {
	switch (c.kind()) {
	case Color::Rgb:     return c.value();
	case Color::Indexed: return xterm256_rgb(c.index());
	case Color::Default: return fallback;
	}
	return fallback;
}

// WHICH TIERS ARRIVE HERE, because two comments in this file had it wrong
// and project.md had it wrong twice more. There is one production caller,
// compositor.cpp's software-composite branch, and it is taken only for
// Sixel, ITerm2 and Kitty. Half-blocks and KittyAlpha both present the
// frame as TEXT -- compose_halfblocks() writes Cells and KittyAlpha sends
// the overlay beside an ordinary present() -- so an attribute dropped here
// is lost on three tiers and kept on the rest. section 8.244.
QRect rasterize_into(QImage &dst, const CellBuffer &frame, const QFont &font,
                     const QRect &cells, const TerminalGround &ground) {
	const int cw = GridMetrics::cw(), ch = GridMetrics::ch();
	if (dst.isNull()) return QRect();
	QRect r = cells.intersected(QRect(0, 0, frame.cols(), frame.rows()));
	if (r.isEmpty()) return QRect();
	// Leftwards to the start of a wide cluster the rect cuts in half. The
	// continuation cell carries no glyph, so a region beginning there paints
	// nothing and leaves the previous frame showing through -- the one way a
	// smaller repaint can be WRONG rather than merely partial.
	int from = r.left();
	for (int y = r.top(); y <= r.bottom(); ++y)
		while (from > 0 && frame.at(from, y).width == 0) --from;
	r.setLeft(from);

	// The terminal's own, where it answered for both; otherwise the two
	// constants that stood here as locals. Kept under the same names because
	// everything below reads them as "what a Color::Default cell is", which
	// is unchanged -- what changed is who decides. section 8.250.
	const QRgb default_bg = ground.default_bg, default_fg = ground.default_fg;
	QPainter p(&dst);
	QFontMetrics fm(font);
	p.fillRect(r.x() * cw, r.y() * ch, r.width() * cw, r.height() * ch,
	           QColor::fromRgb(default_bg));
	for (int y = r.top(); y <= r.bottom(); ++y)
		for (int x = r.left(); x <= r.right(); ++x) {
			const Cell &c = frame.at(x, y);
			if (c.width == 0) continue;
			QRgb fg = rgb_for(c.fg, default_fg);
			QRgb bg = rgb_for(c.bg, default_bg);
			if (c.attrs & Attr::Reverse) std::swap(fg, bg);
			if (bg != default_bg || (c.attrs & Attr::Reverse))
				p.fillRect(x * cw, y * ch, cw * c.width, ch, QColor::fromRgb(bg));
			if (c.ch != QStringLiteral(" ")) {
				QFont f = font;
				f.setBold(c.attrs & Attr::Bold);
				f.setItalic(c.attrs & Attr::Italic);
				f.setUnderline(c.attrs & Attr::Underline);
				// Strike was the one QFont-expressible attribute this did
				// not map, so a struck heading kept its line on a terminal
				// with no graphics and lost it on one with pictures --
				// sixel, iTerm2 and kitty. The other three were here from
				// the start, which is what made the omission read as
				// deliberate.
				//
				// Dim is not a font property and is applied to the PEN
				// below instead -- see dim_toward_ground() above, which
				// carries the rule and the two options it was chosen
				// over. It is named here because a reader counting rows
				// in this block is asking which attributes reach the
				// pixels, and the answer for Dim is now yes.
				// section 8.244.
				//
				// Blink is not here either, and unlike Dim it is not a
				// policy anybody can settle. This function rasterises ONE
				// still frame for a terminal with a picture protocol --
				// sixel, iTerm2 and kitty -- and a
				// blink is a property of a sequence of frames. There is no
				// image of blinking text; there is an image of it lit and
				// an image of it dark, and choosing either silently answers
				// a question the cell did not ask.
				//
				// So a blinking cell rasterises as ordinary text and the
				// attribute is dropped HERE and nowhere else: the SGR path
				// in theme.cpp emits it, so a terminal doing its own text
				// keeps the blink, and only the pixels lose it. Recorded
				// rather than approximated, because an invented rendering
				// -- brightening, say -- would make a picture tier disagree
				// with the text tier about what the frame says, with
				// nothing failing to report it. section 8.238.
				f.setStrikeOut(c.attrs & Attr::Strike);
				p.setFont(f);
				// Bold and Dim together do NOT cancel, and this matches
				// what the text tier already sends: sgr_sequence() emits 1
				// and 2 both, so a terminal doing its own text draws a
				// heavy stroke in a faint colour. f.setBold() is above and
				// the faint pen is here, so the pixel tiers say the same
				// thing rather than one attribute eating the other.
				// ECMA-48 gives the two a single cancelling code, SGR 22
				// "normal intensity", which is what says they are two ends
				// of one property rather than two properties -- and is
				// also why neither is allowed to silently win here.
				const QRgb ink = (c.attrs & Attr::Dim)
				    ? dim_toward_ground(fg, bg) : fg;
				// BRAILLE IS DRAWN AND NOT WRITTEN. The font the grid is
				// measured with has none, so Qt would take it from some
				// fallback, at that font's advance and not a cell's; and a
				// curve wants its dots to meet across two cells.
				if (c.ch.size() == 1 && c.ch.at(0).unicode() >= 0x2800
				    && c.ch.at(0).unicode() <= 0x28ff) {
					static const uchar bit[] = { 0x01, 0x08, 0x02, 0x10,
					                             0x04, 0x20, 0x40, 0x80 };
					const qreal dw = cw / 2.0, dh = ch / 4.0;
					const qreal side = qMin(dw, dh) * 0.75;
					for (int i = 0; i < 8; ++i) {
						const int dx = i % 2, dy = i / 2;
						if (!(c.ch.at(0).unicode() & bit[i])) continue;
						const QPointF corner(x * cw + dx * dw + (dw - side) / 2,
						                     y * ch + dy * dh + (dh - side) / 2);
						p.fillRect(QRectF(corner, QSizeF(side, side)),
						           QColor::fromRgb(ink));
					}
					continue;
				}
				p.setPen(QColor::fromRgb(ink));
				p.drawText(x * cw, y * ch + fm.ascent(), c.ch);
			}
		}
	p.end();
	return r;
}

QImage rasterize(const CellBuffer &frame, const QFont &font,
                 const TerminalGround &ground) {
	QImage img(frame.cols() * GridMetrics::cw(),
	           frame.rows() * GridMetrics::ch(),
	           QImage::Format_ARGB32_Premultiplied);
	// The same ground the rasteriser is about to paint with. It was a second
	// copy of the constant, so a caller handing this a light ground would
	// have got a light frame over a dark fill anywhere the rasteriser did
	// not reach.
	img.fill(ground.default_bg);
	rasterize_into(img, frame, font, QRect(0, 0, frame.cols(), frame.rows()),
	               ground);
	return img;
}

// ---- halfblock fallback ----------------------------------------------------
static QRgb blend(QRgb over, int a, QRgb under) {
	return qRgb((qRed(over)   * a + qRed(under)   * (255 - a)) / 255,
	            (qGreen(over) * a + qGreen(under) * (255 - a)) / 255,
	            (qBlue(over)  * a + qBlue(under)  * (255 - a)) / 255);
}

QByteArray encode_kitty_virtual(quint32 id, const QImage &img, int cols, int rows) {
	// Transmit and create the virtual placement in one escape, which the
	// specification allows: a=T with U=1. q=2 is quiet mode, so the terminal
	// answers nothing -- a reply here would be read as input by whatever host
	// application the placeholders are being printed through.
	QByteArray png;
	QBuffer buf(&png);
	buf.open(QIODevice::WriteOnly);
	img.save(&buf, "PNG");
	buf.close();
	const QByteArray b64 = png.toBase64();

	// Chunked by kitty_chunks(), like every other transmitter here, rather
	// than by a second loop of its own. The second loop wrote each
	// continuation as "\033_G" followed by ",m=" -- a LEADING COMMA, so the
	// control data opened with an empty item where kitty reads a
	// comma-separated list of key=value.
	//
	// It could not be seen from the only fixture that existed: a 2x2 image
	// PNG-compresses far under one chunk, so the continuation branch was
	// never taken. Measured with 200x200 of noise, a transmit came out as
	// three chunks with two of them opening on a comma.
	//
	// Sharing the one chunker is the fix rather than repairing the spelling,
	// because two emitters of one wire format are two things to be wrong and
	// only one of them was being exercised.
	const QByteArray ctrl = "a=T,U=1,q=2,f=100,i=" + QByteArray::number(id)
	                      + ",c=" + QByteArray::number(cols)
	                      + ",r=" + QByteArray::number(rows);
	return kitty_chunks(ctrl, b64);
}

void compose_kitty_placeholders(CellBuffer &frame, quint32 id,
                                const QRect &cell_rect, bool has_clip,
                                const QRect &clip) {
	const bool wide_id = id >= (1u << 24);
	const int msb = int((id >> 24) & 0xFF);
	// The top byte indexes the diacritic table directly, and it cannot
	// reach the end of it: a byte is 0..255 and the table holds 297. That
	// was a runtime `continue` here which could never fire -- a guard
	// reading like a bound on a value that already has one. Said where it
	// is actually decided instead, so that shrinking the table below 256
	// fails the build rather than silently dropping the third diacritic a
	// wide id needs. The r and c guards below are NOT this case: a
	// terminal can be wider or taller than the table is long.
	static_assert(255 < KITTY_DIACRITIC_COUNT,
	              "a kitty id's top byte indexes KITTY_DIACRITICS");
	for (int r = 0; r < cell_rect.height(); ++r) {
		for (int c = 0; c < cell_rect.width(); ++c) {
			const int X = cell_rect.x() + c, Y = cell_rect.y() + r;
			if (X < 0 || Y < 0 || X >= frame.cols() || Y >= frame.rows()) continue;
			// The producer's clip, beside the grid's own bound. These cells
			// go in through at(), which is the raw accessor and honours no
			// buffer clip, so this is the only place that can refuse one.
			if (has_clip && !clip.contains(QPoint(X, Y))) continue;
			if (r >= KITTY_DIACRITIC_COUNT || c >= KITTY_DIACRITIC_COUNT) continue;
			QString cluster;
			cluster += QString::fromUcs4(reinterpret_cast<const char32_t *>(
			    &KITTY_PLACEHOLDER), 1);
			cluster += QString::fromUcs4(&KITTY_DIACRITICS[r], 1);
			cluster += QString::fromUcs4(&KITTY_DIACRITICS[c], 1);
			if (wide_id) cluster += QString::fromUcs4(&KITTY_DIACRITICS[msb], 1);
			Cell &cell = frame.at(X, Y);
			cell.ch = cluster;
			cell.fg = Color::rgb(qRgb(int((id >> 16) & 0xFF),
			                          int((id >> 8) & 0xFF), int(id & 0xFF)));
			cell.attrs = {};
			cell.width = 1;
		}
	}
}

int align_text_document(QTextDocument *doc, QSize cell_px) {
	if (!doc || !cell_px.isValid() || cell_px.width() <= 0 || cell_px.height() <= 0)
		return 0;
	const int cw = cell_px.width(), ch = cell_px.height();
	const auto round_up = [](double v, int step) {
		return double((int(v) + step - 1) / step * step);
	};

	// Collected first, applied afterwards. Editing a fragment's format through
	// a cursor changes the document, and the block iterator being walked is
	// not guaranteed to survive that.
	struct Edit { int start, end; QTextImageFormat format; };
	QVector<Edit> edits;

	for (QTextBlock b = doc->begin(); b != doc->end(); b = b.next()) {
		for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
			const QTextFragment f = it.fragment();
			if (!f.isValid()) continue;
			const QTextCharFormat cf = f.charFormat();
			if (!cf.isImageFormat()) continue;
			QTextImageFormat img = cf.toImageFormat();

			double w = img.width(), h = img.height();
			if (w <= 0 || h <= 0) {
				// Unset in the format, so the layout would use the resource's
				// natural size and undo any rounding. Resolve it and write it
				// back explicitly.
				const QVariant res = doc->resource(QTextDocument::ImageResource,
				                                  QUrl(img.name()));
				QSize natural;
				if (res.canConvert<QImage>()) natural = res.value<QImage>().size();
				else if (res.canConvert<QPixmap>()) natural = res.value<QPixmap>().size();
				if (natural.isEmpty()) continue;      // unknowable: leave it
				if (w <= 0) w = natural.width();
				if (h <= 0) h = natural.height();
			}
			const double aw = round_up(w, cw), ah = round_up(h, ch);
			if (aw == img.width() && ah == img.height()) continue;
			img.setWidth(aw);
			img.setHeight(ah);
			edits.append({f.position(), f.position() + f.length(), img});
		}
	}

	for (const Edit &e : edits) {
		QTextCursor cur(doc);
		cur.setPosition(e.start);
		cur.setPosition(e.end, QTextCursor::KeepAnchor);
		cur.setCharFormat(e.format);
	}
	return int(edits.size());
}

QSize cells(QSize image_px, QSize cell_px) {
	if (!cell_px.isValid() || cell_px.width() <= 0 || cell_px.height() <= 0)
		return QSize();                 // nothing was measured; say so
	if (image_px.width() <= 0 || image_px.height() <= 0) return QSize();
	return QSize((image_px.width() + cell_px.width() - 1) / cell_px.width(),
	             (image_px.height() + cell_px.height() - 1) / cell_px.height());
}

void compose_halfblocks(CellBuffer &frame, const QImage &src, const QRect &cell_rect,
                       const TerminalGround &ground, bool has_clip,
                       const QRect &clip) {
	// A null image has nothing to composite, and asking it for pixels is not
	// quiet about it. The sampling below clamps to width() - 1, which is -1
	// when there is no width, and QImage::pixel() answers an out-of-range
	// coordinate with a qWarning and the value 12345 -- so a null placement
	// drew nothing and printed TWO WARNINGS PER CELL while doing it. In a TUI
	// that is stderr, which is the terminal: a 40x20 placement puts 1600 lines
	// of "QImage::pixel: coordinate (-1,-1) out of range" through the screen
	// the library is drawing.
	//
	// The library's own routes are already guarded -- the overlay registry
	// skips a null image and the pixel-surface harvest skips a zero-size
	// widget -- so this is the public entry point answering for itself.
	// compose_halfblocks() is declared in qtty/graphics.h and an application
	// may call it, or append a CellImage of its own to CellBuffer::images.
	if (src.isNull()) return;
	if (cell_rect.width() <= 0 || cell_rect.height() <= 0) return;

	// THE SAMPLING, REMEMBERED. Every cell area-samples the image, and what
	// that costs is set by the IMAGE's resolution rather than by the cell
	// count: mean() below strides to at most 16 samples an axis within each
	// cell's slice of the image, so a 400x120 picture stretched over a
	// 200x60 terminal gives each cell a 2x2 slice and about four reads,
	// while one at the terminal's own 2000x1140 gives it 10x19 and about
	// 190 -- some 2.3 million for the frame. Measured on a quiet machine,
	// this function alone: 2.44 ms for the first and 12.33 ms for the
	// second, against 0.19 and 0.23 ms replayed. 8.602 has the method; the
	// 4.15 ms in 8.598 and 8.599 is a render_now() delta on the low-
	// resolution fixture and under load, which is why it is smaller than
	// the figure its own prose describes. 8.599.
	//
	// TWO CALLERS, and both hand over a stable identity, which is what makes
	// a cache keyed on one possible. The overlay fallback tier in
	// Compositor::render_once() passes Overlay::image(), a QImage whose
	// identity 8.598's own cache already holds still while the source and
	// the opacity do not change. The placement fallback tier in
	// AnsiBackend::present() passes `ci.pixmap.toImage()`, built fresh on
	// every frame -- and that was expected to defeat the cache outright
	// until it was measured: QPixmap::toImage() hands back the PIXMAP's
	// cacheKey, the same value on every call, on Qt 5 and Qt 6 alike. So a
	// toolbar's icons are sampled once rather than once a frame too.
	//
	// WHAT IS REPLAYED IS THE COMPOSER'S WRITE, NOT THE CELL. The four tiers
	// below do not all assign a whole cell, and the first version of this
	// cached one as though they did. Three of them deliberately LEAVE a
	// field: the leaning and half-covered tiers set the glyph and keep
	// whatever background was behind the uncovered half, and the translucent
	// tier tints the background and keeps the glyph. A whole-cell replay
	// therefore carries the FIRST frame's background under every later
	// frame's icon, and the first frame's text under every later scrim --
	// which is not a cache at all, it is a freeze.
	//
	// So each written cell records which of the two halves the composer
	// assigned, and the replay assigns exactly that much:
	//
	//   Whole  both -- ink in both halves of differing colour
	//   Glyph  ch, fg, attrs, width -- a lean or a half-covered cell
	//   Tint   bg alone -- the translucent tier
	//
	// AND THE ONE READ IS VALIDATED. Only the translucent tier reads the
	// frame: `rgb_for(cell.bg, under_default)`, the colour it blends over.
	// A Tint entry therefore carries the background it read, and a candidate
	// hit is refused unless every one of them still holds that colour. That
	// is what makes a scrim cacheable rather than excluded: text changing
	// under it moves ch and fg, which a Tint does not read and does not
	// write, so the entry stays good -- while a pane changing colour under
	// it invalidates the entry it would have falsified.
	//
	// Validated in a pass of its own before anything is written, because a
	// partial replay would be worse than a miss.
	//
	// THE KEY IS EVERY OTHER INPUT THE ANSWER HAS. The image's identity, the
	// cell rect, all three ground fields, the clip, and the frame's extent --
	// which matters because cells outside it are skipped, so the SET of
	// writes depends on it. Bounded at two entries like cell_paint.cpp's
	// tiling cache, and cleared with the application for the same reason.
	//
	// The image is keyed by cacheKey(), which is a property of a QImage's
	// data and does NOT change when an unshared image is painted into in
	// place. For the library's own caller that is closed upstream -- the
	// faded copy is rebuilt, and so newly identified, whenever either input
	// moves --
	// and it is the same exposure cell_paint.cpp's tiling cache carries for
	// a QPixmap. An application compositing its own image into a frame
	// should hand over a new QImage rather than repaint one.
	enum Wrote : quint8 { Whole, Glyph, Tint };
	struct Written {
		QPoint at;
		Cell cell;
		Color under;              // the bg a Tint blended over
		Wrote wrote = Whole;
	};
	struct Composited {
		qint64 key = 0;
		QRect rect, clip;
		QRgb under = 0, dfg = 0, dbg = 0;
		bool has_clip = false;
		int cols = 0, rows = 0;
		QVector<Written> cells;
	};
	static thread_local QVector<Composited> cache;
	static thread_local bool registered = false;
	if (!registered) {
		registered = true;
		qAddPostRoutine([] { cache.clear(); });
	}
	const auto same_key = [&](const Composited &c) {
		return c.key == src.cacheKey() && c.rect == cell_rect
		    && c.under == ground.composite_under && c.dfg == ground.default_fg
		    && c.dbg == ground.default_bg && c.has_clip == has_clip
		    && c.clip == clip && c.cols == frame.cols()
		    && c.rows == frame.rows();
	};
	for (const Composited &c : cache) {
		if (!same_key(c)) continue;
		bool still = true;
		for (const Written &w : c.cells)
			if (w.wrote == Tint && frame.at(w.at.x(), w.at.y()).bg != w.under) {
				still = false;
				break;
			}
		// On to the next entry rather than out of the loop: two entries can
		// share a key and differ only in the background a Tint read, which
		// is exactly what a scrim alternating over two panes produces.
		if (!still) continue;
		for (const Written &w : c.cells) {
			Cell &cell = frame.at(w.at.x(), w.at.y());
			if (w.wrote != Tint) {
				cell.ch = w.cell.ch;
				cell.fg = w.cell.fg;
				cell.attrs = w.cell.attrs;
				cell.width = w.cell.width;
			}
			if (w.wrote != Glyph) cell.bg = w.cell.bg;
		}
		return;
	}

	const QImage img = src.convertToFormat(QImage::Format_ARGB32);
	const QRgb under_default = ground.composite_under;
	QVector<Written> written;
	// The smaller of the two bounds on how many cells can be written: a
	// placement larger than the frame is clipped to the frame, and one
	// smaller than it reserves only what it can fill.
	const qint64 span = qint64(cell_rect.width()) * cell_rect.height();
	written.reserve(int(qMin(span, qint64(frame.cols()) * frame.rows())));
	// The MEAN of the half cell, and not one pixel out of it. This sampled
	// the single pixel at the centre of each half, which is right for a
	// photograph -- where a cell covers a few pixels of a smooth image and
	// any of them stands for the rest -- and loses an ICON, where the ink is
	// a two-pixel stroke and most of the half cell is transparent.
	//
	// Measured when the "too small to be a picture" rule moved here from
	// CellPaintEngine::drawPixmap(): a 16x16 tick and a double tick, which an
	// 8-pixel-wide cell covers in two, each lost their LEFT cell entirely --
	// the sample point landed in the transparent gap beside the stroke, so
	// half the mark was not absent in colour but absent altogether. A red
	// status light and a grey one lost their RIGHT cell the same way. Point
	// sampling a shape is a lottery whose stake is the shape.
	//
	// So three numbers per half, where there was one pixel:
	//
	//   col   the alpha-weighted mean, which is the colour of the INK rather
	//         than of the ink averaged with the transparency around it
	//   peak  the greatest alpha, which says whether any of this half is
	//         solid -- the tier below is chosen on it, so a translucent wash
	//         (every pixel part-transparent) is still a wash and an icon's
	//         thin stroke (a few pixels opaque) is still a mark
	//   cov   the mean alpha, which is how MUCH of the half is inked, and is
	//         the only thing that separates two marks of one colour
	//
	// Strided to at most 16 samples an axis, and read through constScanLine()
	// rather than pixel(), so a 40x20-cell placement costs a bounded scan.
	struct Half { QRgb col; int peak; int cov; };
	const auto mean = [&](int x0, int x1, int y0, int y1) -> Half {
		x0 = qBound(0, x0, img.width() - 1);
		x1 = qBound(x0 + 1, x1, img.width());
		y0 = qBound(0, y0, img.height() - 1);
		y1 = qBound(y0 + 1, y1, img.height());
		qint64 r = 0, g = 0, b = 0, a = 0, n = 0;
		int peak = 0;
		const int sx = qMax(1, (x1 - x0) / 16), sy = qMax(1, (y1 - y0) / 16);
		for (int y = y0; y < y1; y += sy) {
			const QRgb *const line =
			    reinterpret_cast<const QRgb *>(img.constScanLine(y));
			for (int x = x0; x < x1; x += sx) {
				const QRgb px = line[x];
				const int al = qAlpha(px);
				r += qint64(qRed(px)) * al;
				g += qint64(qGreen(px)) * al;
				b += qint64(qBlue(px)) * al;
				a += al;
				++n;
				peak = qMax(peak, al);
			}
		}
		Half h;
		h.peak = peak;
		h.cov = n > 0 ? int(a / n) : 0;
		h.col = a > 0 ? qRgb(int(r / a), int(g / a), int(b / a)) : qRgb(0, 0, 0);
		return h;
	};
	const auto close = [](QRgb a, QRgb b) {
		return qAbs(qRed(a) - qRed(b)) + qAbs(qGreen(a) - qGreen(b))
		     + qAbs(qBlue(a) - qBlue(b)) < 24;
	};
	for (int cy = 0; cy < cell_rect.height(); ++cy)
		for (int cx = 0; cx < cell_rect.width(); ++cx) {
			const int X = cell_rect.x() + cx, Y = cell_rect.y() + cy;
			if (X < 0 || Y < 0 || X >= frame.cols() || Y >= frame.rows()) continue;
			// The producer's clip, beside the grid's own bound. These cells
			// go in through at() as the placeholder tier's do, so the
			// buffer's own clip would not refuse them either.
			//
			// The SAMPLING is deliberately not narrowed with it: the slice
			// below is derived from the cell's position within cell_rect, so
			// skipping a cell leaves every other cell sampling exactly the
			// pixels it sampled before. That is what makes a clipped surface
			// show the same picture with less of it, rather than the whole
			// picture compressed -- the fault 8.501 had to crop the image to
			// avoid when the clip could not travel.
			if (has_clip && !clip.contains(QPoint(X, Y))) continue;
			// The slice of the image this cell covers, and its two halves,
			// derived from the cell's position within cell_rect so that a
			// picture wider than one cell is sampled ACROSS rather than
			// repeated.
			const int x0 = cx * img.width() / cell_rect.width();
			const int x1 = qMax(x0 + 1, (cx + 1) * img.width() / cell_rect.width());
			const int y0 = cy * img.height() / cell_rect.height();
			const int y1 = qMax(y0 + 1, (cy + 1) * img.height() / cell_rect.height());
			const int mid = qMax(y0 + 1, (y0 + y1) / 2);
			const Half top = mean(x0, x1, y0, mid);
			const Half bot = mean(x0, x1, mid, qMax(mid + 1, y1));
			if (top.peak < 40 && bot.peak < 40) continue;      // transparent
			Cell &cell = frame.at(X, Y);
			Written note;
			note.at = QPoint(X, Y);
			note.under = cell.bg;              // only a Tint will read it
			if (top.peak > 200 && bot.peak > 200) {            // ink in both
				// Two halves of one colour differ only in how much of each
				// is inked, and for a single-hued icon that is the only
				// difference there is. Compared by colour alone, a ring, a
				// tick and a double tick all came out as the same two solid
				// cells -- and the project that draws those three requires
				// them to stay apart for a reader who cannot tell one tick
				// from two, so colour was never the carrier.
				//
				// Twice the ink and a clear absolute gap, so a nearly-even
				// cell keeps the solid block rather than flickering between
				// halves on noise.
				const bool same = close(top.col, bot.col);
				const bool lean_top = same && top.cov > bot.cov * 2
				                   && top.cov - bot.cov > 24;
				const bool lean_bot = same && bot.cov > top.cov * 2
				                   && bot.cov - top.cov > 24;
				if (lean_top || lean_bot) {
					cell.ch = lean_top ? QStringLiteral("▀")
					                   : QStringLiteral("▄");
					cell.fg = Color::rgb(lean_top ? top.col : bot.col);
					note.wrote = Glyph;             // the bg is kept
				} else {                                       // 2 pixels
					cell.ch = QStringLiteral("▀");
					cell.fg = Color::rgb(top.col);
					cell.bg = Color::rgb(bot.col);
					note.wrote = Whole;
				}
				cell.attrs = {}; cell.width = 1;
			} else if (top.peak > 200 || bot.peak > 200) {     // half-covered
				const bool top_half = top.peak > 200;
				cell.ch = top_half ? QStringLiteral("▀") : QStringLiteral("▄");
				cell.fg = Color::rgb(top_half ? top.col : bot.col);
				// keep whatever bg is behind the uncovered half
				cell.attrs = {}; cell.width = 1;
				note.wrote = Glyph;
			} else {                                           // translucent:
				const int a = qMax(top.peak, bot.peak);        // tint bg,
				const QRgb over = top.peak >= bot.peak ? top.col : bot.col;
				const QRgb under = rgb_for(cell.bg, under_default);
				cell.bg = Color::rgb(blend(over, a, under));   // glyph stays
				note.wrote = Tint;   // reads note.under: validated on replay
			}
			note.cell = cell;
			written.append(note);
		}

	// Nothing written is nothing to remember -- a placement entirely outside
	// the frame, or an image transparent in every cell. Storing it would be
	// harmless and would also mean a later hit replaying no writes, which is
	// indistinguishable from a correct miss and so unprovable either way.
	if (written.isEmpty()) return;
	Composited made;
	made.key = src.cacheKey();
	made.rect = cell_rect;
	made.under = ground.composite_under;
	made.dfg = ground.default_fg;
	made.dbg = ground.default_bg;
	made.has_clip = has_clip;
	made.clip = clip;
	made.cols = frame.cols();
	made.rows = frame.rows();
	made.cells = written;
	if (cache.size() >= 2) cache.removeFirst();
	cache.append(made);
}

} // namespace Qtty
