#include "qtty/paint.h"
#include <QFont>
#include <QGlyphRun>
#include <QHash>
#include <QLoggingCategory>
#include <QPainter>
#include <QRawFont>

namespace Qtty {

namespace { Q_LOGGING_CATEGORY(lc_glyphs, "qtty.render.glyphs", QtInfoMsg) }

using Letters = QHash<quint32, QChar>;

// The letter each glyph of a face stands for: what the face answers for every
// letter there is, turned round. The first of several, so a space is a space
// and not a no-break one. Once for each face, some milliseconds.
static const Letters &letters_of(const QRawFont &face) {
	static QHash<QString, Letters> known;
	const QString key = face.familyName() + QLatin1Char('/') + face.styleName();
	const auto had = known.constFind(key);
	if (had != known.constEnd()) return *had;
	Letters letters;
	QVector<QChar> all;
	for (uint c = 0x20; c < 0xfffe; ++c)
		if (!QChar(ushort(c)).isSurrogate()) all.append(QChar(ushort(c)));
	QVector<quint32> glyphs(all.size());
	int found = int(glyphs.size());
	if (face.glyphIndexesForChars(all.constData(), int(all.size()),
	                              glyphs.data(), &found))
		for (int i = 0; i < found; ++i)
			if (glyphs[i] && !letters.contains(glyphs[i]))
				letters.insert(glyphs[i], all[i]);
	qCDebug(lc_glyphs, "%s has %d glyphs that stand for a letter",
	        qUtf8Printable(key), int(letters.size()));
	return *known.insert(key, letters);
}

bool draw_glyph_run(QPainter &painter, const QPointF &position, const QGlyphRun &run) {
	if (!dynamic_cast<CellPaintEngine *>(painter.paintEngine())) return false;
	const QRawFont face = run.rawFont();
	const auto glyphs = run.glyphIndexes();
	const auto places = run.positions();
	const int count = int(qMin(glyphs.size(), places.size()));
	if (!face.isValid() || !count) return true;       // Qt draws nothing either
	const Letters &letters = letters_of(face);
	const auto advances = face.advancesForGlyphIndexes(glyphs);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
	// What the run was made from, where Qt kept it: it has the letters of a
	// ligature, which the face has no way back from.
	const QString source = run.sourceString();
	const auto from = run.stringIndexes();
	const bool has_source = !source.isEmpty() && from.size() == glyphs.size();
#endif
	const auto text_of = [&](int i) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
		if (has_source) {
			const auto next = i + 1 < count ? from[i + 1] : source.size();
			return source.mid(from[i], qMax<qsizetype>(1, next - from[i]));
		}
#endif
		return QString(letters.value(glyphs[i], QChar(QChar::ReplacementCharacter)));
	};

	const QFont before = painter.font();
	QFont font = before;
	font.setFamily(face.familyName());
	font.setPixelSize(qMax(1, qRound(face.pixelSize())));
	font.setWeight(QFont::Weight(face.weight()));
	font.setStyle(face.style());
	font.setUnderline(run.underline());
	font.setStrikeOut(run.strikeOut());
	font.setOverline(run.overline());
	painter.setFont(font);
	// Letters that follow each other are drawn as one text, since a text's
	// columns are counted from where it starts.
	int unknown = 0;
	for (int first = 0; first < count;) {
		QString text;
		int i = first;
		do {
			const QString letter = text_of(i);
			unknown += letter == QString(QChar(QChar::ReplacementCharacter));
			text += letter;
			++i;
		} while (i < count && places[i].y() == places[first].y()
		         && qAbs(places[i].x() - places[i - 1].x() - advances[i - 1].x())
		                < qMax(1.0, advances[i - 1].x() / 2));
		painter.drawText(position + places[first], text);
		first = i;
	}
	if (unknown)
		qCDebug(lc_glyphs, "%d of %d glyphs of %s stand for no one letter",
		        unknown, count, qUtf8Printable(face.familyName()));
	painter.setFont(before);
	return true;
}

} // namespace Qtty
