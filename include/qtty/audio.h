// qtty/audio.h -- sound played by the terminal qtty is drawing on
// (project.md 8.816).
//
// An emulator, a player or a game running on a terminal has nowhere to send
// its sound but the machine it runs on, which is often not the one in front
// of the person. A terminal that implements the `media` APC
// (doc/terminal-standards.md, "Proposed: video and audio"; BeerSSH does)
// plays it where the person is: PCM goes to the terminal, over a socket the
// terminal's own SSH connection forwards where it named one, and in the
// terminal stream otherwise.
//
// Every call is safe without such a terminal -- on a desktop, without a
// terminal, or on one that did not answer -- and does nothing there:
// audio_available() says which, and a program with its own desktop sound
// path asks it first.
//
// The format is interleaved signed 16-bit little-endian PCM, the one the
// protocol names. A stream's clock is its sample count, which is what
// audio_sync_next_frame() is stated in.
#pragma once
#include <QByteArray>
#include <QtGlobal>

namespace Qtty {

// Whether the terminal plays sound: it answered the media query with a PCM
// format, and qtty is driving it -- so ask once exec() has taken the
// terminal, from a timer or a slot, not while building the window before
// it, when nothing has answered yet and the answer is always no.
bool audio_available();

// Opens a stream at `rate` frames a second with `channels` channels, and
// returns its number, 1 to 255; 0 where nothing plays, or where the terminal
// named rates or channel counts that leave this one out.
int audio_open(int rate, int channels);

// Queues PCM for `stream` and returns how many bytes were taken: whole
// frames only, and no more than about a second ahead of the stream's own
// clock since it was opened, so a caller that offers all it has is paced by
// it. What is not taken is the caller's to offer again.
qint64 audio_write(int stream, const QByteArray &pcm);

// Ends `stream`; what the terminal holds still plays.
void audio_close(int stream);

// The next frame is shown when `stream` has been heard up to `sample`
// frames, and is held no more than 2 s. Needs synchronised output (?2026);
// without it the call does nothing.
void audio_sync_next_frame(int stream, qint64 sample);

} // namespace Qtty
