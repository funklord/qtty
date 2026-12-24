// src/graphics/sixel_rows.h -- how far down the screen a sixel may reach.
//
// INTERNAL. Not shipped in include/qtty/.
//
// A SIXEL THAT REACHES THE LAST ROW SCROLLS THE SCREEN. The cursor goes to the
// line under the picture, and where there is none the screen moves up to make
// one: the menu bar went off the top, and every frame after it was a row out.
// Measured in xterm 398, which moves up as soon as the picture's last band of
// six pixel rows and one band more do not fit; neither DECSET 8452 nor leaving
// out the last band's end keeps it still.
//
// So a sixel stops above the last row and that row is drawn in cells. The mode
// that turns the scrolling off, 80, is not used: it puts the picture at the
// top left corner, and set and reset change places between a VT340 and what
// emulators, xterm among them, have made of it over the years.
#pragma once

namespace Qtty {

// The rows of the terminal a sixel may cover, counted from the top; `cell_h` is
// the terminal's cell in pixels. A picture of any height from any row: its last
// band may be five pixel rows longer than it is, and one more band has to fit.
inline int sixel_rows(int rows, int cell_h) {
	const int over = 5 + 6;
	const int left_out = (over + cell_h - 1) / cell_h;
	return rows > left_out ? rows - left_out : 0;
}

} // namespace Qtty
