// src/core/bidi.h -- right-to-left text on a cell grid: Arabic letters in
// their joined forms, and clusters in the order the eye meets them.
//
// INTERNAL. Two callers need it and they used to disagree: text arriving
// through QPainter, which Qt has already split into directional runs, and
// text a style writes straight into the buffer with CellBuffer::text(),
// which nothing had split at all. qtty asks the terminal not to reorder
// (BDSM explicit, ansi_backend.cpp), so whatever leaves here in logical
// order is read back to front.
#pragma once
#include <QString>
#include <QVector>

namespace Qtty {

// One cluster of a string, shaped, in visual order. `from` is where it began
// in the LOGICAL string, so a caller holding an index into the text -- a
// mnemonic -- can find the cell it landed on.
struct VisualCluster {
	QString text;
	int from = 0;
};

// Whether any character of `s` can move or take another form. False for
// nearly every string, and the callers' fast path rests on it.
bool has_right_to_left(const QString &s);

// Arabic letters replaced by the presentation form their neighbours ask for,
// lam-alef fused into its one-cell ligature. Logical order in and out. The
// terminals that shape leave these alone and the ones that do not -- xterm,
// kitty, alacritty -- show a joined word instead of separate letters.
//
// `from`, when given, receives the index in `s` of each QChar returned.
QString shape_arabic(const QString &s, QVector<int> *from = nullptr);

// `s` shaped and laid out by the Unicode bidirectional algorithm, left to
// right. `base` is the paragraph direction, Auto meaning the first strong
// character's.
QVector<VisualCluster> visual_clusters(const QString &s,
                                       Qt::LayoutDirection base);

// The cell, counted from where `shown` was written, holding the character at
// `index` of `full`; -1 when eliding cut it off. `shown` is `full` or what
// elide_to_cells() left of it.
int cell_of_index(const QString &shown, const QString &full, int index,
                  Qt::LayoutDirection base);

} // namespace Qtty
