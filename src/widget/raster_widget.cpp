// raster_widget.cpp -- Qtty::RasterWidget: painted pixels, drawn on a
// terminal as well as it can draw them. qtty/raster_widget.h says what and
// why; project.md 8.803 has the decisions and what was measured.
#include "qtty/raster_widget.h"
#include "qtty/application.h"
#include "qtty/graphics.h"
#include "qtty/grid.h"
#include "../render/content_hash.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <algorithm>
#include <climits>
#include <cmath>
#include <initializer_list>
#include <optional>

namespace Qtty {

namespace {

// ---- the user's settings ---------------------------------------------------

int env_word(const char *name, std::initializer_list<const char *> words) {
	const QByteArray v = qgetenv(name).trimmed().toLower();
	if (v.isEmpty()) return -1;
	int i = 0;
	for (const char *w : words) {
		if (v == w) return i;
		++i;
	}
	return -1;
}

int env_number(const char *name, int fallback) {
	bool ok = false;
	const int v = qEnvironmentVariableIntValue(name, &ok);
	return ok && v >= 0 ? v : fallback;
}

RasterWidget::Dither resolve_dither(RasterWidget::Dither wanted,
                                    Capabilities::ColorDepth depth) {
	const int env = env_word("QTTY_RASTER_DITHER",
	                         {"auto", "none", "ordered", "diffusion"});
	if (env >= 0) wanted = RasterWidget::Dither(env);
	if (wanted != RasterWidget::Dither::Auto) return wanted;
	return depth <= Capabilities::Ansi16 ? RasterWidget::Dither::Ordered
	                                     : RasterWidget::Dither::None;
}

// What the terminal's font can draw, from TERM, as the rest of qtty decides
// it (the Linux console's plain dots in ansi_backend.cpp). Not the locale:
// every other widget is drawn in UTF-8 whatever LANG says, and one widget
// downgrading alone would be the only thing on the screen that did.
struct Font {
	bool console = false;   // cp437's blocks and shades; no quadrants, no braille
	bool ascii = false;     // nothing past ASCII
};

Font terminal_font() {
	const QByteArray term = qgetenv("TERM");
	Font f;
	f.console = term == "linux";
	f.ascii = term == "dumb" || term == "ansi" || term.startsWith("vt");
	return f;
}

// ---- the palette the terminal was negotiated down to -----------------------

// One quantised colour: the terminal's own ground, an index, or (true
// colour) an exact value.
struct Shade {
	bool ground = false;
	int index = -1;
	QRgb rgb = 0;
	bool operator==(const Shade &o) const {
		if (ground || o.ground) return ground == o.ground;
		return index == o.index && (index >= 0 || rgb == o.rgb);
	}
	bool operator!=(const Shade &o) const { return !(*this == o); }
	Color color() const {
		if (ground) return Color();
		return index >= 0 ? Color::indexed(quint8(index)) : Color::rgb(rgb);
	}
};

// xterm's sixteen, which is what most terminals start from; the real ones
// were not asked for, and the nearest of these is the nearest of theirs
// for every terminal that kept the usual order.
const QRgb kAnsi16[16] = {
	0x000000, 0xcd0000, 0x00cd00, 0xcdcd00, 0x0000ee, 0xcd00cd, 0x00cdcd, 0xe5e5e5,
	0x7f7f7f, 0xff0000, 0x00ff00, 0xffff00, 0x5c5cff, 0xff00ff, 0x00ffff, 0xffffff,
};

int distance(QRgb a, QRgb b) {
	const int dr = qRed(a) - qRed(b), dg = qGreen(a) - qGreen(b),
	          db = qBlue(a) - qBlue(b);
	return 2 * dr * dr + 4 * dg * dg + 3 * db * db;
}

int luminance(QRgb c) {
	return (qRed(c) * 299 + qGreen(c) * 587 + qBlue(c) * 114) / 1000;
}

class Palette {
public:
	explicit Palette(Capabilities::ColorDepth depth) : depth_(depth) {}
	Capabilities::ColorDepth depth() const { return depth_; }

	Shade nearest(QRgb c) const {
		Shade s;
		c &= 0xffffff;
		switch (depth_) {
		case Capabilities::Mono:
			s.ground = true;
			return s;
		case Capabilities::TrueColor:
			s.rgb = c;
			return s;
		case Capabilities::Ansi16:
			s.index = nearest_of(kAnsi16, 16, c);
			s.rgb = kAnsi16[s.index];
			return s;
		case Capabilities::Xterm256:
			break;
		}
		const auto level = [](int v) {
			return v < 48 ? 0 : v < 115 ? 1 : qMin(5, (v - 35) / 40);
		};
		const auto value = [](int l) { return l ? 55 + 40 * l : 0; };
		const int r = level(qRed(c)), g = level(qGreen(c)), b = level(qBlue(c));
		const QRgb cube = qRgb(value(r), value(g), value(b)) & 0xffffff;
		const int avg = (qRed(c) + qGreen(c) + qBlue(c)) / 3;
		const int gi = qBound(0, (avg - 3) / 10, 23);
		const QRgb grey = qRgb(8 + 10 * gi, 8 + 10 * gi, 8 + 10 * gi) & 0xffffff;
		if (distance(grey, c) < distance(cube, c)) {
			s.index = 232 + gi;
			s.rgb = grey;
		} else {
			s.index = 16 + 36 * r + 6 * g + b;
			s.rgb = cube;
		}
		return s;
	}

	// Every colour it can choose, for the ordered dither's partner: the
	// sixteen, or the cube and the greys (the sixteen below them being the
	// terminal's to define, which nearest() does not hand out either).
	const QVector<Shade> &entries() const {
		if (entries_.isEmpty() && depth_ == Capabilities::Ansi16)
			for (int i = 0; i < 16; ++i) {
				Shade e; e.index = i; e.rgb = kAnsi16[i]; entries_.append(e);
			}
		if (entries_.isEmpty() && depth_ == Capabilities::Xterm256)
			for (int i = 16; i < 256; ++i) {
				Shade e; e.index = i;
				if (i < 232) {
					const auto v = [](int l) { return l ? 55 + 40 * l : 0; };
					const int c = i - 16;
					e.rgb = qRgb(v(c / 36), v(c / 6 % 6), v(c % 6)) & 0xffffff;
				} else {
					const int g = 8 + 10 * (i - 232);
					e.rgb = qRgb(g, g, g) & 0xffffff;
				}
				entries_.append(e);
			}
		return entries_;
	}

	// The Linux console shows only the first eight as a background.
	static Shade dim(const Shade &s) {
		if (s.ground || s.index < 8 || s.index > 15) return s;
		Shade d;
		d.index = nearest_of(kAnsi16, 8, s.rgb);
		d.rgb = kAnsi16[d.index];
		return d;
	}

private:
	static int nearest_of(const QRgb *table, int n, QRgb c) {
		int best = 0, best_d = INT_MAX;
		for (int i = 0; i < n; ++i) {
			const int dd = distance(table[i], c);
			if (dd < best_d) { best_d = dd; best = i; }
		}
		return best;
	}
	Capabilities::ColorDepth depth_;
	mutable QVector<Shade> entries_;
};

// 4x4 Bayer, 0..15: a dither that is the same on every frame, so a still
// part of a moving picture does not shimmer and costs no cells to resend.
const int kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

double bayer(int x, int y) { return (kBayer[y & 3][x & 3] + 0.5) / 16.0 - 0.5; }

// Every pixel of the canvas as a Shade, dithered. A pixel with no alpha is
// the ground (an invalid letterbox).
QVector<Shade> quantise(const QImage &canvas, const Palette &pal,
                        RasterWidget::Dither dither) {
	const int w = canvas.width(), h = canvas.height();
	QVector<Shade> out(w * h);
	const bool diffuse = dither == RasterWidget::Dither::Diffusion
	                  && pal.depth() != Capabilities::TrueColor;
	const bool ordered = dither == RasterWidget::Dither::Ordered
	                  && pal.depth() != Capabilities::TrueColor;
	QVector<float> err(diffuse ? 2 * 3 * (w + 2) : 0, 0.0f);
	for (int y = 0; y < h; ++y) {
		const QRgb *line = reinterpret_cast<const QRgb *>(canvas.constScanLine(y));
		float *cur = diffuse ? err.data() + (y & 1) * 3 * (w + 2) : nullptr;
		float *next = diffuse ? err.data() + ((y + 1) & 1) * 3 * (w + 2) : nullptr;
		if (diffuse) std::fill(next, next + 3 * (w + 2), 0.0f);
		for (int x = 0; x < w; ++x) {
			const QRgb px = line[x];
			Shade &s = out[y * w + x];
			if (qAlpha(px) < 128) { s.ground = true; continue; }
			int r = qRed(px), g = qGreen(px), b = qBlue(px);
			if (ordered) {
				// Between two colours rather than pushed by an offset: the
				// nearest, and the nearest to the point as far past the
				// pixel as the nearest falls short of it. The threshold
				// picks the second for the share of the way the pixel lies
				// towards it -- so a colour the palette has exactly stays
				// exactly that, which an offset added to every pixel
				// turned into its neighbours (measured: pure red on 16
				// colours drawn half in dark red).
				const Shade p0 = pal.nearest(px);
				const int er = r - qRed(p0.rgb), eg = g - qGreen(p0.rgb),
				          eb = b - qBlue(p0.rgb);
				s = p0;
				if (!er && !eg && !eb) continue;
				// The partner: the colour whose line from the nearest
				// passes closest to the pixel, on the pixel's side.
				double best = 1e18, best_t = 0;
				Shade p1 = p0;
				for (const Shade &q : pal.entries()) {
					const int dr = qRed(q.rgb) - qRed(p0.rgb),
					          dg = qGreen(q.rgb) - qGreen(p0.rgb),
					          db = qBlue(q.rgb) - qBlue(p0.rgb);
					const int len = dr * dr + dg * dg + db * db;
					if (!len) continue;
					const double t = double(er * dr + eg * dg + eb * db) / len;
					if (t <= 0) continue;
					const double tc = qMin(t, 1.0);
					const double xr = er - tc * dr, xg = eg - tc * dg, xb = eb - tc * db;
					const double miss = 2 * xr * xr + 4 * xg * xg + 3 * xb * xb;
					if (miss < best) { best = miss; best_t = tc; p1 = q; }
				}
				if ((bayer(x, y) + 0.5) < best_t) s = p1;
				continue;
			}
			if (diffuse) {
				r += int(cur[3 * (x + 1)]);
				g += int(cur[3 * (x + 1) + 1]);
				b += int(cur[3 * (x + 1) + 2]);
			}
			r = qBound(0, r, 255); g = qBound(0, g, 255); b = qBound(0, b, 255);
			s = pal.nearest(qRgb(r, g, b));
			if (diffuse && !s.ground) {
				const float er = r - qRed(s.rgb), eg = g - qGreen(s.rgb),
				            eb = b - qBlue(s.rgb);
				const float e[3] = {er, eg, eb};
				for (int c = 0; c < 3; ++c) {
					cur[3 * (x + 2) + c] += e[c] * 7 / 16;
					next[3 * x + c] += e[c] * 3 / 16;
					next[3 * (x + 1) + c] += e[c] * 5 / 16;
					next[3 * (x + 2) + c] += e[c] * 1 / 16;
				}
			}
		}
	}
	return out;
}

// Every pixel's brightness as one of `levels` steps, dithered, 0 the
// darkest. The ground is step 0 on a dark terminal and the top on a light
// one, so it stays unmarked either way.
QVector<int> levels_of(const QImage &canvas, int levels, RasterWidget::Dither dither,
                       bool dark) {
	const int w = canvas.width(), h = canvas.height();
	QVector<int> out(w * h);
	const double step = 255.0 / (levels - 1);
	const bool diffuse = dither == RasterWidget::Dither::Diffusion;
	const bool ordered = dither == RasterWidget::Dither::Ordered;
	// Stretched to the picture's own range first. With only the terminal's
	// ink to draw with, brightness is the whole picture, and an orange logo
	// on dark grey -- both mid-dark -- came out as an even scatter of dots
	// with the letters barely in it.
	int lo = 255, hi = 0;
	for (int y = 0; y < h; ++y) {
		const QRgb *line = reinterpret_cast<const QRgb *>(canvas.constScanLine(y));
		for (int x = 0; x < w; ++x)
			if (qAlpha(line[x]) >= 128) {
				const int l = luminance(line[x]);
				lo = qMin(lo, l);
				hi = qMax(hi, l);
			}
	}
	if (hi - lo < 16) { lo = 0; hi = 255; }
	QVector<float> err(diffuse ? 2 * (w + 2) : 0, 0.0f);
	for (int y = 0; y < h; ++y) {
		const QRgb *line = reinterpret_cast<const QRgb *>(canvas.constScanLine(y));
		float *cur = diffuse ? err.data() + (y & 1) * (w + 2) : nullptr;
		float *next = diffuse ? err.data() + ((y + 1) & 1) * (w + 2) : nullptr;
		if (diffuse) std::fill(next, next + (w + 2), 0.0f);
		for (int x = 0; x < w; ++x) {
			const QRgb px = line[x];
			if (qAlpha(px) < 128) {
				out[y * w + x] = dark ? 0 : levels - 1;
				continue;
			}
			double v = (luminance(px) - lo) * 255.0 / (hi - lo);
			if (ordered) v += bayer(x, y) * step;
			if (diffuse) v += cur[x + 1];
			const int l = qBound(0, int(std::lround(v / step)), levels - 1);
			out[y * w + x] = l;
			if (diffuse) {
				const float e = float(v - l * step);
				cur[x + 2] += e * 7 / 16;
				next[x] += e * 3 / 16;
				next[x + 1] += e * 5 / 16;
				next[x + 2] += e * 1 / 16;
			}
		}
	}
	return out;
}

// ---- the tiers -------------------------------------------------------------

QSize subpixels(RasterWidget::Tier t) {
	switch (t) {
	case RasterWidget::Tier::Halfblock: return QSize(1, 2);
	case RasterWidget::Tier::Quadrant: return QSize(2, 2);
	case RasterWidget::Tier::Braille: return QSize(2, 4);
	default: return QSize(1, 1);
	}
}

// Indexed by which of the four quarters are foreground: 1 top left, 2 top
// right, 4 bottom left, 8 bottom right.
const char16_t kQuadrant[16] = {
	u' ', 0x2598, 0x259D, 0x2580, 0x2596, 0x258C, 0x259E, 0x259B,
	0x2597, 0x259A, 0x2590, 0x259C, 0x2584, 0x2599, 0x259F, 0x2588,
};

struct Out {
	QString ch = QStringLiteral(" ");
	Color fg, bg;
	Attrs attrs;
};

QString glyph(char16_t c) { return QString(QChar(c)); }

// A cell of one colour.
Out flat(const Shade &s, bool console) {
	Out o;
	if (s.ground) return o;
	if (console && s.index >= 8) {          // a bright background: none there
		o.ch = glyph(0x2588);
		o.fg = s.color();
		return o;
	}
	o.bg = s.color();
	return o;
}

// Two colours over a mask of `fg` parts, the glyph for the mask given.
Out two(char16_t mask_glyph, char16_t inverse_glyph, const Shade &fg,
        const Shade &bg, bool console) {
	Out o;
	Shade f = fg, b = bg;
	char16_t g = mask_glyph;
	// The ground cannot be a foreground; and on the console a bright colour
	// can only be one.
	if (f.ground || (console && b.index >= 8 && f.index < 8)) {
		std::swap(f, b);
		g = inverse_glyph;
	}
	if (console) b = Palette::dim(b);
	o.ch = glyph(g);
	o.fg = f.color();
	o.bg = b.color();
	return o;
}

QRgb rgb_of(const Shade &s, QRgb ground) { return s.ground ? ground : s.rgb; }

void halfblocks(const QImage &canvas, const Palette &pal, RasterWidget::Dither dither,
                bool console, QVector<Out> &out, int cols, int rows) {
	const QVector<Shade> q = quantise(canvas, pal, dither);
	const int w = canvas.width();
	for (int y = 0; y < rows; ++y)
		for (int x = 0; x < cols; ++x) {
			const Shade &t = q[(2 * y) * w + x], &b = q[(2 * y + 1) * w + x];
			out[y * cols + x] = t == b ? flat(t, console)
			                           : two(0x2580, 0x2584, t, b, console);
		}
}

void quadrants(const QImage &canvas, const Palette &pal, RasterWidget::Dither dither,
               QRgb ground, QVector<Out> &out, int cols, int rows) {
	const QVector<Shade> q = quantise(canvas, pal, dither);
	const int w = canvas.width();
	for (int y = 0; y < rows; ++y)
		for (int x = 0; x < cols; ++x) {
			const Shade px[4] = {q[(2 * y) * w + 2 * x], q[(2 * y) * w + 2 * x + 1],
			                     q[(2 * y + 1) * w + 2 * x],
			                     q[(2 * y + 1) * w + 2 * x + 1]};
			// The commonest colour, then the one farthest from it.
			int best = 0, best_n = 0;
			for (int i = 0; i < 4; ++i) {
				int n = 0;
				for (int j = 0; j < 4; ++j) n += px[i] == px[j];
				if (n > best_n) { best_n = n; best = i; }
			}
			const Shade a = px[best];
			if (best_n == 4) { out[y * cols + x] = flat(a, false); continue; }
			int far = -1, far_d = -1;
			for (int i = 0; i < 4; ++i) {
				if (px[i] == a) continue;
				const int dd = distance(rgb_of(px[i], ground), rgb_of(a, ground));
				if (dd > far_d) { far_d = dd; far = i; }
			}
			const Shade b = px[far];
			int mask = 0;
			for (int i = 0; i < 4; ++i) {
				const QRgb c = rgb_of(px[i], ground);
				if (px[i] == a || (px[i] != b
				    && distance(c, rgb_of(a, ground)) <= distance(c, rgb_of(b, ground))))
					mask |= 1 << i;
			}
			out[y * cols + x] = two(kQuadrant[mask], kQuadrant[15 & ~mask], a, b,
			                        false);
		}
}

// Braille's dot for the subpixel at (x, y) of a 2x4 cell.
int braille_bit(int x, int y) {
	static const int bits[4][2] = {{0x01, 0x08}, {0x02, 0x10}, {0x04, 0x20},
	                               {0x40, 0x80}};
	return bits[y][x];
}

void braille(const QImage &canvas, const Palette &pal, RasterWidget::Dither dither,
             bool dark, QVector<Out> &out, int cols, int rows) {
	const int w = canvas.width();
	if (pal.depth() == Capabilities::Mono) {
		// Dots where the picture is lit: bright on a dark terminal, dark on
		// a light one, in the terminal's own ink.
		const QVector<int> l = levels_of(canvas, 2, dither, dark);
		for (int y = 0; y < rows; ++y)
			for (int x = 0; x < cols; ++x) {
				int bits = 0;
				for (int sy = 0; sy < 4; ++sy)
					for (int sx = 0; sx < 2; ++sx)
						if (l[(4 * y + sy) * w + 2 * x + sx] == (dark ? 1 : 0))
							bits |= braille_bit(sx, sy);
				Out o;
				if (bits) o.ch = glyph(char16_t(0x2800 + bits));
				out[y * cols + x] = o;
			}
		return;
	}
	// In colour the dots are the brighter half of the cell and the ground
	// the darker, each its mean colour.
	for (int y = 0; y < rows; ++y)
		for (int x = 0; x < cols; ++x) {
			QRgb px[8];
			bool clear[8];
			int sum = 0, n = 0;
			for (int i = 0; i < 8; ++i) {
				px[i] = canvas.pixel(2 * x + i % 2, 4 * y + i / 2);
				clear[i] = qAlpha(px[i]) < 128;
				if (!clear[i]) { sum += luminance(px[i]); ++n; }
			}
			const int mean = n ? sum / n : 0;
			int bits = 0;
			long lit[3] = {}, dim[3] = {};
			int nl = 0, nd = 0;
			for (int i = 0; i < 8; ++i) {
				if (clear[i]) continue;
				const bool on = luminance(px[i]) > mean;
				long *acc = on ? lit : dim;
				acc[0] += qRed(px[i]); acc[1] += qGreen(px[i]); acc[2] += qBlue(px[i]);
				if (on) { bits |= braille_bit(i % 2, i / 2); ++nl; } else ++nd;
			}
			Shade bg;
			bg.ground = true;
			if (nd && nd + nl == 8)
				bg = pal.nearest(qRgb(int(dim[0] / nd), int(dim[1] / nd), int(dim[2] / nd)));
			Out o;
			o.bg = bg.color();
			if (nl) {
				o.ch = glyph(char16_t(0x2800 + bits));
				o.fg = pal.nearest(qRgb(int(lit[0] / nl), int(lit[1] / nl),
				                        int(lit[2] / nl))).color();
			}
			out[y * cols + x] = o;
		}
	Q_UNUSED(dither);
}

void shades(const QImage &canvas, const Palette &pal, RasterWidget::Dither dither,
            bool dark, bool console, QVector<Out> &out, int cols, int rows) {
	if (pal.depth() != Capabilities::Mono) {
		// A coloured space: ASCII, and as fine as one pixel a cell can be.
		const QVector<Shade> q = quantise(canvas, pal, dither);
		for (int i = 0; i < cols * rows; ++i) out[i] = flat(q[i], console);
		return;
	}
	static const char16_t ramp[5] = {u' ', 0x2591, 0x2592, 0x2593, 0x2588};
	const QVector<int> l = levels_of(canvas, 5, dither, dark);
	for (int i = 0; i < cols * rows; ++i) {
		Out o;
		o.ch = glyph(ramp[dark ? l[i] : 4 - l[i]]);
		out[i] = o;
	}
}

void characters(const QImage &canvas, const Palette &pal, RasterWidget::Dither dither,
                bool dark, QVector<Out> &out, int cols, int rows) {
	static const char ramp[] = " .:-=+*#%@";
	const int n = int(sizeof ramp) - 1;
	const QVector<int> l = levels_of(canvas, n, dither, dark);
	for (int y = 0; y < rows; ++y)
		for (int x = 0; x < cols; ++x) {
			const int i = y * cols + x;
			Out o;
			o.ch = QString(QChar(ramp[dark ? l[i] : n - 1 - l[i]]));
			const QRgb px = canvas.pixel(x, y);
			if (pal.depth() != Capabilities::Mono && qAlpha(px) >= 128)
				o.fg = pal.nearest(px).color();
			out[i] = o;
		}
}

} // namespace

// ---- the widget ------------------------------------------------------------

struct RasterWidget::Private {
	Tier tier = Tier::Auto;
	Dither dither = Dither::Auto;
	Smoothing smoothing = Smoothing::Auto;
	int max_fps = 0, max_pixels = 0;
	Tier drawn = Tier::Auto;

	// The frame cap: when the last frame was made, and whether a repaint is
	// already asked for to send the one held back.
	QElapsedTimer since;
	bool held = false;

	// The last cell frame, replayed while nothing it was made of moved: a
	// widget is painted whenever anything on the screen changes, and the
	// dither is the expensive part.
	struct Key {
		quint64 pixels = 0;
		QSize cells;
		Tier tier = Tier::Auto;
		Capabilities::ColorDepth depth = Capabilities::Mono;
		Dither dither = Dither::Auto;
		Smoothing smoothing = Smoothing::Auto;
		QRgb ground = 0;
		bool console = false;
		QSize cell_px;
		bool operator==(const Key &o) const {
			return pixels == o.pixels && cells == o.cells && tier == o.tier
			    && depth == o.depth && dither == o.dither
			    && smoothing == o.smoothing && ground == o.ground
			    && console == o.console && cell_px == o.cell_px;
		}
	};
	bool cached = false;
	Key key;
	QVector<Out> out;
	bool last_was_picture = false;
	std::optional<CellImage> picture;   // the last one placed, for the cap
};

RasterWidget::RasterWidget(QWidget *parent, Qt::WindowFlags f)
    : PixelSurface(parent, f), d(new Private) {}

RasterWidget::~RasterWidget() = default;

void RasterWidget::set_tier(Tier t) { d->tier = t; update(); }
RasterWidget::Tier RasterWidget::tier() const { return d->tier; }
void RasterWidget::set_dither(Dither t) { d->dither = t; update(); }
RasterWidget::Dither RasterWidget::dither() const { return d->dither; }
void RasterWidget::set_smoothing(Smoothing s) { d->smoothing = s; update(); }
RasterWidget::Smoothing RasterWidget::smoothing() const { return d->smoothing; }
void RasterWidget::set_max_fps(int f) { d->max_fps = qMax(0, f); }
int RasterWidget::max_fps() const { return d->max_fps; }
void RasterWidget::set_max_picture_pixels(int n) { d->max_pixels = qMax(0, n); update(); }
int RasterWidget::max_picture_pixels() const { return d->max_pixels; }
RasterWidget::Tier RasterWidget::tier_drawn() const { return d->drawn; }

RasterWidget::Tier RasterWidget::resolve_tier(const Capabilities &caps,
                                              bool pictures) const {
	Tier t = d->tier;
	const int env = env_word("QTTY_RASTER_TIER", {"auto", "picture", "halfblock",
	                                              "quadrant", "braille", "shade",
	                                              "ascii"});
	if (env >= 0) t = Tier(env);
	const bool mono = caps.color == Capabilities::Mono;
	const Font font = terminal_font();
	if (t == Tier::Picture && !pictures) t = Tier::Auto;
	if (t == Tier::Auto) {
		if (pictures) return Tier::Picture;
		t = mono ? Tier::Braille : Tier::Halfblock;
	}
	if (t == Tier::Picture || t == Tier::Ascii) return t;
	// Down the ladder to what the terminal's colours and font can show.
	if (mono && (t == Tier::Halfblock || t == Tier::Quadrant)) t = Tier::Braille;
	if (font.ascii)                         // a coloured space is ASCII
		return mono ? Tier::Ascii : Tier::Shade;
	if (font.console && t == Tier::Quadrant) t = Tier::Halfblock;
	if (font.console && t == Tier::Braille) t = Tier::Shade;
	return t;
}

int raster_picture_cap(const RasterWidget *w) {
	if (w->resolve_tier(capabilities(), pixel_surfaces()) != RasterWidget::Tier::Picture)
		return 0;
	return env_number("QTTY_RASTER_PIXELS", w->max_picture_pixels());
}

void RasterWidget::paint_terminal(CellPaintDevice *dev, const Paint &how) {
	const int cols = how.cells.width(), rows = how.cells.height();
	if (cols <= 0 || rows <= 0 || how.visible.isEmpty()) return;
	const Capabilities caps = capabilities();
	const Tier tier = resolve_tier(caps, pixel_surfaces());

	// The link's cap, the user's over the program's: inside the interval
	// the last frame stands, and one repaint is asked for at its end.
	const int fps = env_number("QTTY_RASTER_FPS", d->max_fps);
	const bool replay = fps > 0 && d->since.isValid() && tier == d->drawn
	                 && d->since.elapsed() < 1000 / fps
	                 && (tier == Tier::Picture) == d->last_was_picture
	                 && (tier == Tier::Picture || d->cached);
	if (replay && !d->held) {
		d->held = true;
		QPointer<RasterWidget> self(this);
		QTimer::singleShot(int(1000 / fps - d->since.elapsed()) + 1, this, [self] {
			if (!self) return;
			self->d->held = false;
			self->d->since = QElapsedTimer();
			self->update();
		});
	}
	d->drawn = tier;

	if (tier == Tier::Picture) {
		// A held-back picture is the one already placed, placed again by
		// its key -- which costs a placement, not an upload. Harvesting
		// here would render the new frame and send it, which is what the
		// cap is for not doing.
		d->last_was_picture = true;
		if (replay && d->picture.has_value()) {
			CellImage again = *d->picture;
			again.cell_rect = how.cells;
			dev->placements.append(again);
			return;
		}
		d->since.restart();
		const int before = dev->placements.size();
		how.harvest(raster_picture_cap(this));
		if (dev->placements.size() > before) d->picture = dev->placements.last();
		else d->picture.reset();
		return;
	}
	d->last_was_picture = false;

	if (!replay) {
		const Font font = terminal_font();
		const TerminalGround ground = TerminalGround::from(caps);
		const QSize sub = subpixels(tier);
		QImage painted = how.render();
		if (painted.format() != QImage::Format_ARGB32)
			painted = painted.convertToFormat(QImage::Format_ARGB32);
		Private::Key key;
		key.pixels = content_hash(painted.constBits(), size_t(painted.sizeInBytes()));
		key.cells = how.cells.size();
		key.tier = tier;
		key.depth = caps.color;
		key.dither = resolve_dither(d->dither, caps.color);
		key.smoothing = d->smoothing;
		key.ground = ground.default_bg;
		key.console = font.console;
		key.cell_px = caps.cell_px;
		if (!d->cached || !(d->key == key)) {
			const bool smooth = d->smoothing != Smoothing::Nearest;
			const QImage canvas = painted.scaled(cols * sub.width(), rows * sub.height(),
			                                     Qt::IgnoreAspectRatio,
			                                     smooth ? Qt::SmoothTransformation
			                                            : Qt::FastTransformation)
			                          .convertToFormat(QImage::Format_ARGB32);
			const Palette pal(caps.color);
			const bool dark = luminance(ground.default_bg) < 128;
			d->out = QVector<Out>(cols * rows);
			switch (tier) {
			case Tier::Halfblock:
				halfblocks(canvas, pal, key.dither, font.console, d->out, cols, rows);
				break;
			case Tier::Quadrant:
				quadrants(canvas, pal, key.dither, ground.composite_under, d->out,
				          cols, rows);
				break;
			case Tier::Braille:
				braille(canvas, pal, key.dither, dark, d->out, cols, rows);
				break;
			case Tier::Shade:
				shades(canvas, pal, key.dither, dark, font.console, d->out, cols, rows);
				break;
			default:
				characters(canvas, pal, key.dither, dark, d->out, cols, rows);
				break;
			}
			d->key = key;
			d->cached = true;
		}
		d->since.restart();
	}

	CellBuffer &buffer = dev->buffer();
	for (int y = 0; y < rows; ++y)
		for (int x = 0; x < cols; ++x) {
			const int bx = how.cells.left() + x, by = how.cells.top() + y;
			if (!how.visible.contains(bx, by)) continue;
			const Out &o = d->out[y * cols + x];
			buffer.put_cluster(bx, by, o.ch, o.fg, o.bg, o.attrs);
		}
}

} // namespace Qtty
