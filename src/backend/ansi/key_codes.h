// key_codes.h -- where a key is on the keyboard, as desktop Qt says it.
//
// QKeyEvent::nativeScanCode() on an X11 or Wayland desktop is the X key code,
// which is the Linux evdev code plus 8: the key's PLACE, the same whatever
// the layout. A program that reads keys by place -- a game's WASD on an
// AZERTY keyboard, an emulator's pad -- reads that. On a terminal the place
// comes from the kitty keyboard protocol: flag 4 sends the key's code in the
// standard PC-101 layout beside the one typed, and its own codes name the
// keys with no character (keypad, modifiers, media). These tables turn both
// into the code a desktop would have given, so one program reads one number
// on both.
//
// 0 where the place is not known, which is what Qt itself reports for a key
// event made up by a program.
#pragma once
#include <QtGlobal>
#include <qnamespace.h>

namespace Qtty {

// X key code for a key named by its character in the US layout (kitty's
// base-layout key, or the key code itself where no base was sent), or 0.
inline quint32 x11_keycode_of_character(uint c) {
	if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
	static const char row1[] = "qwertyuiop";      // evdev 16..25
	static const char row2[] = "asdfghjkl";       // 30..38
	static const char row3[] = "zxcvbnm";         // 44..50
	for (int i = 0; row1[i]; ++i) if (c == uint(row1[i])) return 8 + 16 + i;
	for (int i = 0; row2[i]; ++i) if (c == uint(row2[i])) return 8 + 30 + i;
	for (int i = 0; row3[i]; ++i) if (c == uint(row3[i])) return 8 + 44 + i;
	if (c >= '1' && c <= '9') return 8 + 2 + (c - '1');
	switch (c) {
	case '0':  return 8 + 11;
	case '-':  return 8 + 12;
	case '=':  return 8 + 13;
	case '[':  return 8 + 26;
	case ']':  return 8 + 27;
	case ';':  return 8 + 39;
	case '\'': return 8 + 40;
	case '`':  return 8 + 41;
	case '\\': return 8 + 43;
	case ',':  return 8 + 51;
	case '.':  return 8 + 52;
	case '/':  return 8 + 53;
	case ' ':  return 8 + 57;
	case 27:   return 8 + 1;                      // Escape
	case 13:   return 8 + 28;                     // Return
	case 9:    return 8 + 15;                     // Tab
	case 127:  return 8 + 14;                     // Backspace
	default:   return 0;
	}
}

// X key code for a key Qt names and a terminal sends without a character:
// the cursor block, the function keys, the editing keys.
inline quint32 x11_keycode_of_qt_key(int key) {
	if (key >= Qt::Key_F1 && key <= Qt::Key_F10) return 8 + 59 + (key - Qt::Key_F1);
	if (key >= Qt::Key_F13 && key <= Qt::Key_F24) return 8 + 183 + (key - Qt::Key_F13);
	switch (key) {
	case Qt::Key_F11:       return 8 + 87;
	case Qt::Key_F12:       return 8 + 88;
	case Qt::Key_Escape:    return 8 + 1;
	case Qt::Key_Return:    return 8 + 28;
	case Qt::Key_Tab:
	case Qt::Key_Backtab:   return 8 + 15;
	case Qt::Key_Backspace: return 8 + 14;
	case Qt::Key_Space:     return 8 + 57;
	case Qt::Key_Home:      return 8 + 102;
	case Qt::Key_Up:        return 8 + 103;
	case Qt::Key_PageUp:    return 8 + 104;
	case Qt::Key_Left:      return 8 + 105;
	case Qt::Key_Right:     return 8 + 106;
	case Qt::Key_End:       return 8 + 107;
	case Qt::Key_Down:      return 8 + 108;
	case Qt::Key_PageDown:  return 8 + 109;
	case Qt::Key_Insert:    return 8 + 110;
	case Qt::Key_Delete:    return 8 + 111;
	default:                return 0;
	}
}

// One of the kitty protocol's own key codes, the private-use block from
// 57344: what Qt calls it, its place, and the character it types, if any.
struct KittyKey {
	int qt_key = 0;
	quint32 x11 = 0;
	char16_t text = 0;
};

inline KittyKey kitty_functional_key(int code) {
	// The keypad: Qt reports its digits as the digits, and so does this.
	static const struct { int qt; int evdev; char16_t text; } keypad[] = {
		{Qt::Key_0, 82, u'0'}, {Qt::Key_1, 79, u'1'}, {Qt::Key_2, 80, u'2'},
		{Qt::Key_3, 81, u'3'}, {Qt::Key_4, 75, u'4'}, {Qt::Key_5, 76, u'5'},
		{Qt::Key_6, 77, u'6'}, {Qt::Key_7, 71, u'7'}, {Qt::Key_8, 72, u'8'},
		{Qt::Key_9, 73, u'9'}, {Qt::Key_Period, 83, u'.'},
		{Qt::Key_Slash, 98, u'/'}, {Qt::Key_Asterisk, 55, u'*'},
		{Qt::Key_Minus, 74, u'-'}, {Qt::Key_Plus, 78, u'+'},
		{Qt::Key_Enter, 96, 0}, {Qt::Key_Equal, 117, u'='},
		{Qt::Key_Comma, 121, u','}, {Qt::Key_Left, 75, 0},
		{Qt::Key_Right, 77, 0}, {Qt::Key_Up, 72, 0}, {Qt::Key_Down, 80, 0},
		{Qt::Key_PageUp, 73, 0}, {Qt::Key_PageDown, 81, 0},
		{Qt::Key_Home, 71, 0}, {Qt::Key_End, 79, 0}, {Qt::Key_Insert, 82, 0},
		{Qt::Key_Delete, 83, 0}, {Qt::Key_Clear, 76, 0},
	};
	KittyKey k;
	if (code >= 57399 && code <= 57427) {               // KP_0 .. KP_BEGIN
		const auto &e = keypad[code - 57399];
		k.qt_key = e.qt;
		k.x11 = quint32(8 + e.evdev);
		k.text = e.text;
		return k;
	}
	if (code >= 57376 && code <= 57387) {               // F13 .. F24
		k.qt_key = Qt::Key_F13 + (code - 57376);
		k.x11 = quint32(8 + 183 + (code - 57376));
		return k;
	}
	if (code >= 57388 && code <= 57398) {               // F25 .. F35
		k.qt_key = Qt::Key_F25 + (code - 57388);
		return k;
	}
	const auto set = [&](int qt, int evdev) {
		k.qt_key = qt;
		k.x11 = evdev ? quint32(8 + evdev) : 0;
		return k;
	};
	switch (code) {
	case 57358: return set(Qt::Key_CapsLock, 58);
	case 57359: return set(Qt::Key_ScrollLock, 70);
	case 57360: return set(Qt::Key_NumLock, 69);
	case 57361: return set(Qt::Key_Print, 99);
	case 57362: return set(Qt::Key_Pause, 119);
	case 57363: return set(Qt::Key_Menu, 127);
	case 57428: return set(Qt::Key_MediaPlay, 207);
	case 57429: return set(Qt::Key_MediaPause, 201);
	case 57430: return set(Qt::Key_MediaTogglePlayPause, 164);
	case 57432: return set(Qt::Key_MediaStop, 166);
	case 57433: return set(Qt::Key_AudioForward, 208);
	case 57434: return set(Qt::Key_AudioRewind, 168);
	case 57435: return set(Qt::Key_MediaNext, 163);
	case 57436: return set(Qt::Key_MediaPrevious, 165);
	case 57437: return set(Qt::Key_MediaRecord, 167);
	case 57438: return set(Qt::Key_VolumeDown, 114);
	case 57439: return set(Qt::Key_VolumeUp, 115);
	case 57440: return set(Qt::Key_VolumeMute, 113);
	case 57441: return set(Qt::Key_Shift, 42);
	case 57442: return set(Qt::Key_Control, 29);
	case 57443: return set(Qt::Key_Alt, 56);
	case 57444: return set(Qt::Key_Super_L, 125);
	case 57445: return set(Qt::Key_Hyper_L, 0);
	case 57446: return set(Qt::Key_Meta, 0);
	case 57447: return set(Qt::Key_Shift, 54);
	case 57448: return set(Qt::Key_Control, 97);
	case 57449: return set(Qt::Key_Alt, 100);
	case 57450: return set(Qt::Key_Super_R, 126);
	case 57451: return set(Qt::Key_Hyper_R, 0);
	case 57452: return set(Qt::Key_Meta, 0);
	case 57453: return set(Qt::Key_AltGr, 100);
	case 57454: return k;                       // ISO Level 5: Qt has no name
	default:    return k;
	}
}

} // namespace Qtty
