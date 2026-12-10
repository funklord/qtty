// src/core/bidi.cpp -- see bidi.h.
#include "bidi.h"
#include "qtty/cell.h"
#include <QHash>
#include <QPair>
#include <algorithm>

namespace Qtty {

bool has_right_to_left(const QString &s) {
	for (qsizetype i = 0; i < s.size(); ++i) {
		const QChar c = s.at(i);
		if (c.unicode() < 0x0590) continue;      // nothing below is RTL
		QChar::Direction d = c.direction();
		if (c.isHighSurrogate() && i + 1 < s.size()
		    && s.at(i + 1).isLowSurrogate())
			d = QChar::direction(QChar::surrogateToUcs4(c, s.at(++i)));
		switch (d) {
		case QChar::DirR: case QChar::DirAL: case QChar::DirAN:
		case QChar::DirRLE: case QChar::DirRLO: case QChar::DirRLI:
			return true;
		default:
			break;
		}
	}
	return false;
}

// ---- shaping ---------------------------------------------------------------
namespace {

enum Form { Isolated, Final, Initial, Medial, FormCount };

struct Forms { char16_t at[FormCount] = { 0, 0, 0, 0 }; };

// Every presentation form Unicode gives a single letter, or a lam and an
// alef, keyed by what it decomposes to. Built from Qt's own character data
// rather than typed in, so there is no table here to get one entry wrong in.
//
// FORMS-B FIRST, which is the block every Arabic terminal font carries; the
// letters of Persian, Urdu and the rest are only in FORMS-A, and fill in
// what is still missing.
const QHash<QString, Forms> &form_table() {
	static const QHash<QString, Forms> table = [] {
		QHash<QString, Forms> t;
		const auto add = [&t](char16_t first, char16_t last) {
			for (char16_t u = first; u <= last; ++u) {
				const QChar c(u);
				Form form;
				switch (c.decompositionTag()) {
				case QChar::Isolated: form = Isolated; break;
				case QChar::Final:    form = Final;    break;
				case QChar::Initial:  form = Initial;  break;
				case QChar::Medial:   form = Medial;   break;
				default: continue;
				}
				// A harakat's spacing form decomposes to a space or a
				// tatweel and the mark, and FORMS-A has ligatures of two
				// and three letters no joining rule asks for. Only a lone
				// letter, or the one ligature Arabic requires.
				const QString base = c.decomposition();
				const bool lam_alef = base.size() == 2
				    && base.at(0).unicode() == 0x0644
				    && base.at(1).joiningType() == QChar::Joining_Right;
				if (!lam_alef && (base.size() != 1 || !base.at(0).isLetter()))
					continue;
				char16_t &slot = t[base].at[form];
				if (!slot) slot = u;
			}
		};
		add(0xFE70, 0xFEFC);
		add(0xFB50, 0xFDFF);
		return t;
	}();
	return table;
}

bool joins_next(QChar::JoiningType t) {
	return t == QChar::Joining_Dual || t == QChar::Joining_Left
	    || t == QChar::Joining_Causing;
}

bool joins_previous(QChar::JoiningType t) {
	return t == QChar::Joining_Dual || t == QChar::Joining_Right
	    || t == QChar::Joining_Causing;
}

} // namespace

QString shape_arabic(const QString &s, QVector<int> *from) {
	const int n = int(s.size());
	if (from) {
		from->clear();
		from->reserve(n);
	}
	QString out;
	out.reserve(n);

	// The nearest character either side that takes part in joining: a mark
	// between two letters is transparent and does not part them.
	const auto neighbour = [&](int i, int step) {
		for (i += step; i >= 0 && i < n; i += step)
			if (s.at(i).joiningType() != QChar::Joining_Transparent) return i;
		return -1;
	};
	int fused = -1;                  // an alef its lam has already taken
	for (int i = 0; i < n; ++i) {
		if (i == fused) continue;
		QChar c = s.at(i);
		const QChar::JoiningType type = c.joiningType();
		if (type == QChar::Joining_Dual || type == QChar::Joining_Right
		    || type == QChar::Joining_Left) {
			const int before = neighbour(i, -1), after = neighbour(i, 1);
			const bool prev = before >= 0 && joins_previous(type)
			    && joins_next(s.at(before).joiningType());
			const bool next = after >= 0 && joins_next(type)
			    && joins_previous(s.at(after).joiningType());
			const auto &table = form_table();
			const auto ligature = next && c.unicode() == 0x0644
			    ? table.constFind(QString(c) + s.at(after)) : table.constEnd();
			if (ligature != table.constEnd()) {
				c = QChar(ligature->at[prev ? Final : Isolated]);
				fused = after;
			} else {
				const auto f = table.constFind(QString(c));
				const char16_t u = f == table.constEnd() ? char16_t(0)
				    : f->at[prev ? (next ? Medial : Final)
				                 : (next ? Initial : Isolated)];
				// No such form -- Syriac, N'Ko, a rare Arabic letter --
				// and the letter itself is the best there is.
				if (u) c = QChar(u);
			}
		}
		out += c;
		if (from) from->append(i);
	}
	return out;
}

// ---- order -----------------------------------------------------------------
// The Unicode bidirectional algorithm, UAX #9, for one paragraph that is one
// line. The rule names are the standard's, so it can be read beside it.
//
// WRITTEN OUT rather than asked of QTextLayout, which has no public way to
// give the order back: caret positions were tried, and at the first letter
// of a right-to-left run the answer is the edge of the run before it, so one
// letter per run landed in the wrong word. Asking also needs fonts, and so
// an application, from a layer that needs neither. The suite lays the same
// strings out with Qt and compares, so the two cannot part quietly.
namespace {

using Dir = QChar::Direction;

struct BidiChar {
	char32_t u = 0;
	int   at = 0;                // its first QChar
	Dir   type = QChar::DirON;   // as the rules leave it
	Dir   orig = QChar::DirON;   // as Unicode has it
	uchar level = 0;
	bool  removed = false;       // X9: takes no part in what follows
	int   match = -1;            // an isolate's other end
};

bool is_isolate(Dir d) {
	return d == QChar::DirLRI || d == QChar::DirRLI || d == QChar::DirFSI;
}

// NI of rules N0 to N2: what takes its direction from around it.
bool is_neutral(Dir d) {
	return d == QChar::DirB || d == QChar::DirS || d == QChar::DirWS
	    || d == QChar::DirON || is_isolate(d) || d == QChar::DirPDI;
}

// A number counts as right to left to the neutrals beside it.
Dir strong_of(Dir d) {
	if (d == QChar::DirL) return QChar::DirL;
	if (d == QChar::DirR || d == QChar::DirAN || d == QChar::DirEN)
		return QChar::DirR;
	return QChar::DirON;
}

// P2 and P3: the first strong character's level, isolates passed over.
int first_strong_level(const QVector<BidiChar> &c, int from, int to, int none) {
	for (int i = from; i < to; ++i) {
		if (c[i].orig == QChar::DirL) return 0;
		if (c[i].orig == QChar::DirR || c[i].orig == QChar::DirAL) return 1;
		if (is_isolate(c[i].orig)) {
			if (c[i].match < 0) return none;
			i = c[i].match;
		}
	}
	return none;
}

// X1 to X8.
void explicit_levels(QVector<BidiChar> &c, int base) {
	constexpr int max_depth = 125;
	struct Entry { int level; Dir override; bool isolate; };
	QVector<Entry> stack { { base, QChar::DirON, false } };
	int over_isolate = 0, over_embed = 0, valid_isolate = 0;
	for (int i = 0; i < c.size(); ++i) {
		BidiChar &ch = c[i];
		Dir d = ch.orig;
		const auto next = [&](bool rtl) {
			const int l = stack.last().level;
			return rtl ? (l + 1) | 1 : (l + 2) & ~1;
		};
		const auto take = [&] {
			ch.level = uchar(stack.last().level);
			if (stack.last().override != QChar::DirON)
				ch.type = stack.last().override;
		};
		switch (d) {
		case QChar::DirRLE: case QChar::DirLRE:
		case QChar::DirRLO: case QChar::DirLRO: {
			const bool rtl = d == QChar::DirRLE || d == QChar::DirRLO;
			const int l = next(rtl);
			ch.level = uchar(stack.last().level);
			ch.removed = true;
			if (l <= max_depth && !over_isolate && !over_embed)
				stack.append({ l, d == QChar::DirRLO ? QChar::DirR
				                : d == QChar::DirLRO ? QChar::DirL
				                                     : QChar::DirON, false });
			else if (!over_isolate)
				++over_embed;
			break;
		}
		case QChar::DirRLI: case QChar::DirLRI: case QChar::DirFSI: {
			take();
			const bool rtl = d == QChar::DirRLI
			    || (d == QChar::DirFSI
			        && first_strong_level(c, i + 1, ch.match < 0
			                              ? int(c.size()) : ch.match, 0) == 1);
			const int l = next(rtl);
			if (l <= max_depth && !over_isolate && !over_embed) {
				++valid_isolate;
				stack.append({ l, QChar::DirON, true });
			} else {
				++over_isolate;
			}
			break;
		}
		case QChar::DirPDI:
			if (over_isolate) {
				--over_isolate;
			} else if (valid_isolate) {
				over_embed = 0;
				while (!stack.last().isolate) stack.removeLast();
				stack.removeLast();
				--valid_isolate;
			}
			take();
			break;
		case QChar::DirPDF:
			ch.level = uchar(stack.last().level);
			ch.removed = true;
			if (over_isolate) break;
			if (over_embed) --over_embed;
			else if (!stack.last().isolate && stack.size() > 1)
				stack.removeLast();
			break;
		case QChar::DirBN:
			ch.level = uchar(stack.last().level);
			ch.removed = true;
			break;
		case QChar::DirB:
			ch.level = uchar(base);
			break;
		default:
			take();
		}
	}
}

// W1 to W7, N0 to N2, over one isolating run sequence.
void resolve_sequence(QVector<BidiChar> &c, const QVector<int> &seq,
                      Dir sos, Dir eos) {
	const int n = int(seq.size());
	const auto t = [&](int i) -> Dir & { return c[seq[i]].type; };

	for (int i = 0; i < n; ++i)                                   // W1
		if (t(i) == QChar::DirNSM) {
			const Dir p = i ? t(i - 1) : sos;
			t(i) = i && (is_isolate(p) || p == QChar::DirPDI)
			    ? QChar::DirON : p;
		}
	Dir strong = sos;
	for (int i = 0; i < n; ++i) {                                 // W2
		if (t(i) == QChar::DirL || t(i) == QChar::DirR || t(i) == QChar::DirAL)
			strong = t(i);
		else if (t(i) == QChar::DirEN && strong == QChar::DirAL)
			t(i) = QChar::DirAN;
	}
	for (int i = 0; i < n; ++i)                                   // W3
		if (t(i) == QChar::DirAL) t(i) = QChar::DirR;
	for (int i = 1; i + 1 < n; ++i) {                             // W4
		const Dir p = t(i - 1), q = t(i + 1);
		if (p != q) continue;
		if ((t(i) == QChar::DirES && p == QChar::DirEN)
		    || (t(i) == QChar::DirCS
		        && (p == QChar::DirEN || p == QChar::DirAN)))
			t(i) = p;
	}
	for (int i = 0; i < n; ) {                                    // W5
		if (t(i) != QChar::DirET) { ++i; continue; }
		int j = i;
		while (j < n && t(j) == QChar::DirET) ++j;
		const bool number = (i && t(i - 1) == QChar::DirEN)
		                 || (j < n && t(j) == QChar::DirEN);
		for (; i < j; ++i) if (number) t(i) = QChar::DirEN;
	}
	strong = sos;
	for (int i = 0; i < n; ++i) {                                 // W6, W7
		if (t(i) == QChar::DirES || t(i) == QChar::DirET
		    || t(i) == QChar::DirCS)
			t(i) = QChar::DirON;
		if (t(i) == QChar::DirL || t(i) == QChar::DirR) strong = t(i);
		else if (t(i) == QChar::DirEN && strong == QChar::DirL)
			t(i) = QChar::DirL;
	}

	const Dir embedding = c[seq[0]].level & 1 ? QChar::DirR : QChar::DirL;
	// N0: a pair of brackets goes one way, whichever its contents settle.
	struct Open { char32_t closes; int at; };
	QVector<Open> open;
	QVector<QPair<int, int>> pairs;
	const auto canonical = [](char32_t u) {      // the one pair with a twin
		return u == 0x2329 ? char32_t(0x3008)
		     : u == 0x232A ? char32_t(0x3009) : u;
	};
	for (int i = 0; i < n; ++i) {
		if (t(i) != QChar::DirON) continue;
		const char32_t u = canonical(c[seq[i]].u);
		const char32_t facing = QChar::mirroredChar(u);
		if (facing == u) continue;
		if (QChar::category(u) == QChar::Punctuation_Open) {
			if (open.size() == 63) break;        // BD16's own limit
			open.append({ facing, i });
		} else if (QChar::category(u) == QChar::Punctuation_Close) {
			for (int k = int(open.size()) - 1; k >= 0; --k)
				if (open[k].closes == u) {
					pairs.append({ open[k].at, i });
					open.resize(k);
					break;
				}
		}
	}
	std::sort(pairs.begin(), pairs.end());
	for (const QPair<int, int> &p : std::as_const(pairs)) {
		bool same = false, other = false;
		for (int i = p.first + 1; i < p.second; ++i) {
			const Dir s = strong_of(t(i));
			if (s == embedding) same = true;
			else if (s != QChar::DirON) other = true;
		}
		if (!same && !other) continue;
		Dir to = embedding;
		if (!same) {
			Dir before = sos;
			for (int i = p.first - 1; i >= 0; --i)
				if (strong_of(t(i)) != QChar::DirON) {
					before = strong_of(t(i));
					break;
				}
			to = before;                         // opposite, or embedding
		}
		for (const int at : { p.first, p.second }) {
			t(at) = to;
			for (int i = at + 1; i < n
			     && c[seq[i]].orig == QChar::DirNSM; ++i)
				t(i) = to;
		}
	}
	for (int i = 0; i < n; ) {                                    // N1, N2
		if (!is_neutral(t(i))) { ++i; continue; }
		int j = i;
		while (j < n && is_neutral(t(j))) ++j;
		const Dir before = i ? strong_of(t(i - 1)) : sos;
		const Dir after = j < n ? strong_of(t(j)) : eos;
		for (; i < j; ++i) t(i) = before == after ? before : embedding;
	}
}

// The level of every character of `s`, by the index of its first QChar.
QVector<uchar> bidi_levels(const QString &s, Qt::LayoutDirection direction) {
	QVector<BidiChar> c;
	c.reserve(s.size());
	for (int i = 0; i < int(s.size()); ++i) {
		BidiChar ch;
		ch.at = i;
		ch.u = s.at(i).unicode();
		if (s.at(i).isHighSurrogate() && i + 1 < int(s.size())
		    && s.at(i + 1).isLowSurrogate()) {
			ch.u = QChar::surrogateToUcs4(s.at(i), s.at(i + 1));
			++i;
		}
		ch.type = ch.orig = QChar::direction(ch.u);
		c.append(ch);
	}
	const int n = int(c.size());
	QVector<int> isolates;                                        // BD9
	for (int i = 0; i < n; ++i) {
		if (is_isolate(c[i].orig)) {
			isolates.append(i);
		} else if (c[i].orig == QChar::DirPDI && !isolates.isEmpty()) {
			const int o = isolates.takeLast();
			c[o].match = i;
			c[i].match = o;
		}
	}
	const int base = direction == Qt::LeftToRight ? 0
	               : direction == Qt::RightToLeft ? 1
	               : first_strong_level(c, 0, n, 0);
	explicit_levels(c, base);

	// X10: level runs over what X9 left, joined across isolates.
	QVector<int> kept;
	for (int i = 0; i < n; ++i) if (!c[i].removed) kept.append(i);
	QVector<QVector<int>> runs;
	QVector<int> run_of(n, -1);
	for (int k = 0; k < kept.size(); ++k) {
		if (!k || c[kept[k]].level != c[kept[k - 1]].level)
			runs.append(QVector<int>());
		runs.last().append(kept[k]);
		run_of[kept[k]] = int(runs.size()) - 1;
	}
	QVector<uchar> levels_before;                // explicit, for sos and eos
	for (const BidiChar &ch : std::as_const(c)) levels_before.append(ch.level);
	const auto side = [](int a, int b) {
		return qMax(a, b) & 1 ? QChar::DirR : QChar::DirL;
	};
	for (const QVector<int> &first : std::as_const(runs)) {
		const BidiChar &head = c[first.first()];
		if (head.orig == QChar::DirPDI && head.match >= 0) continue;
		QVector<int> seq = first;
		while (is_isolate(c[seq.last()].orig) && c[seq.last()].match >= 0)
			seq += runs[run_of[c[seq.last()].match]];
		const int level = levels_before[seq.first()];
		const int lo = int(kept.indexOf(seq.first()));
		const int hi = int(kept.indexOf(seq.last()));
		const int prev = lo > 0 ? levels_before[kept[lo - 1]] : base;
		const bool open_end = is_isolate(c[seq.last()].orig);
		const int next = !open_end && hi + 1 < kept.size()
		    ? levels_before[kept[hi + 1]] : base;
		resolve_sequence(c, seq, side(level, prev), side(level, next));
		for (const int i : std::as_const(seq)) {                  // I1, I2
			const Dir d = c[i].type;
			if (c[i].level & 1)
				c[i].level += d == QChar::DirR ? 0 : 1;
			else
				c[i].level += d == QChar::DirR ? 1
				            : d == QChar::DirL ? 0 : 2;
		}
	}
	// A removed character goes where the one before it went.
	for (int i = 0; i < n; ++i)
		if (c[i].removed) c[i].level = i ? c[i - 1].level : uchar(base);
	// L1: the blank end of the line, and what stands before a tab.
	bool trailing = true;
	for (int i = n - 1; i >= 0; --i) {
		const Dir d = c[i].orig;
		if (d == QChar::DirS || d == QChar::DirB) trailing = true;
		else if (d != QChar::DirWS && !is_isolate(d) && d != QChar::DirPDI
		         && !c[i].removed)
			trailing = false;
		if (trailing) c[i].level = uchar(base);
	}
	QVector<uchar> out(s.size(), uchar(base));
	for (const BidiChar &ch : std::as_const(c)) out[ch.at] = ch.level;
	return out;
}

} // namespace

QVector<VisualCluster> visual_clusters(const QString &s,
                                       Qt::LayoutDirection base) {
	QVector<VisualCluster> out;
	const bool bidi = has_right_to_left(s);
	QVector<int> from;
	const QString shaped = bidi ? shape_arabic(s, &from) : s;
	const QVector<QString> clusters = to_clusters(shaped);
	out.reserve(clusters.size());
	int at = 0;
	for (const QString &cl : clusters) {
		out.append({ cl, bidi ? from.value(at) : at });
		at += int(cl.size());
	}
	if (!bidi) return out;

	// By CLUSTER rather than by character, so a mark stays on its letter.
	const QVector<uchar> levels = bidi_levels(shaped, base);
	QVector<uchar> level;
	level.reserve(out.size());
	at = 0;
	int highest = 0;
	for (VisualCluster &v : out) {
		const uchar l = levels.value(at);
		at += int(v.text.size());
		level.append(l);
		highest = qMax(highest, int(l));
		// L4. Every character with a mirror is in the BMP.
		if (l & 1) v.text[0] = v.text.at(0).mirroredChar();
	}
	// L2, from the highest level down to the lowest odd one. The levels are
	// reversed along with the clusters, a run at a level staying one run.
	for (int l = highest; l > 0; --l)
		for (int i = 0; i < out.size(); ) {
			if (level.at(i) < l) { ++i; continue; }
			int j = i;
			while (j < out.size() && level.at(j) >= l) ++j;
			std::reverse(out.begin() + i, out.begin() + j);
			std::reverse(level.begin() + i, level.begin() + j);
			i = j;
		}
	return out;
}

int cell_of_index(const QString &shown, const QString &full, int index,
                  Qt::LayoutDirection base) {
	if (index < 0 || index >= shown.size() || index >= full.size()
	    || shown.at(index) != full.at(index))
		return -1;
	int x = 0, best = -1, best_from = -1;
	// The last cluster to begin at or before the index, since the character
	// may be inside one: a mark on its letter, or an alef its lam took.
	for (const VisualCluster &v : visual_clusters(shown, base)) {
		if (v.from <= index && v.from > best_from) {
			best = x;
			best_from = v.from;
		}
		x += cluster_width(v.text);
	}
	return best;
}

} // namespace Qtty
