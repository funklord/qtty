// src/backend/ansi/ansi_backend.h -- built-in ITerminalBackend over a raw
// ANSI tty (section 5.1). Escape decoding lives here (the backend side of the seam);
// input is pushed to the sink, never polled. Placements render as the
// NoGraphics mosaic tier (section 5.7); richer tiers land with the kitty/sixel
// encoders (section 17.3).
#pragma once
#include <QObject>
#include <QByteArray>
#include <termios.h>
#include "qtty/backend.h"
#include "term_caps.h"
#include "scroll_settle.h"
#include <QElapsedTimer>
#include <QSet>
#include <QHash>
#include <QRect>
#include <QColor>
#include <QVector>
#include <functional>
#include <optional>
#include <utility>
#include "qtty/cell.h"
#include "../../qt_compat.h"

class QTimer;

class QSocketNotifier;

namespace Qtty {

// Exposed so the rules can be tested against a TermCaps built by hand. Doing
// it against a live terminal would mean owning one that answers each way.
Capabilities::GraphicsMode negotiate_graphics(const TermCaps &caps);
Capabilities::ColorDepth negotiate_color(const TermCaps &caps);

// Whether placements should be carried as Unicode placeholders. True only
// where they are both NEEDED and SAFE: inside a host application that would
// otherwise misplace them, on a terminal proven to speak kitty, at a colour
// depth that can carry the image id exactly.
bool use_placeholders(const TermCaps &caps, Capabilities::ColorDepth depth);

// The largest value a CSI parameter may carry. ECMA-48 bounds a sequence's
// parameter COUNT and says nothing about a parameter's VALUE, so the digits
// arrive from the terminal unbounded while the accumulator is an `int` --
// and `kSequenceCap` bounds the buffer's LENGTH, which is a different
// quantity. Measured: `CSI < 0 ; 99999999999 ; 1 M` decoded to a mouse row
// of 1215752190, which is that number wrapped into 32 bits, and
// `InputRouter::on_mouse()` then multiplies a cell by the cell height.
// Signed overflow is undefined behaviour, so this saturates instead.
//
// Two million, which is above every value this decoder has a legitimate use
// for -- a mode number is four digits, a window-op pixel size is four, a
// colour component is three, and the largest Unicode codepoint a key could
// name is 1114111. Saturating here rather than clamping at each reader keeps
// one bound rather than one per consumer, and leaves room downstream: two
// million cells times a cell height is well inside an int.
//
// Declared here rather than beside kSequenceCap in the .cpp so that the
// check asserting the saturation reads the bound instead of repeating it.
constexpr int kCsiParamCap = 2000000;

// The largest grid a RESIZE REPORT may claim. `CSI 8 ; rows ; cols t` is a
// size the other end asserts, which some multiplexers send unsolicited, and
// the guard was `rows > 0 && cols > 0` alone -- so the number on the wire
// became the number `Compositor::compose()` builds its frame at:
// `CellBuffer frame(cells.width(), cells.height())`, and a `Cell` is 48
// bytes. Measured, the report arrived at the sink intact: a claimed
// 2000000x2000000 is 4e12 cells, which is 192 TB of frame buffer, so the
// allocation fails and the application dies on one escape sequence.
//
// A million cells is 48 MB and about six times the largest terminal that
// can exist -- a 4K display with a six-pixel font is roughly 640 by 270, so
// 170,000 cells. The product is what allocates, so the product is what is
// bounded, and it is computed in 64 bits: two parameters at kCsiParamCap
// multiply to 4e12, which does not fit in the `int` they arrive in.
//
// The size from `ioctl(TIOCGWINSZ)` is NOT bounded by this and does not need
// to be. It is the kernel's answer about a real terminal rather than a claim
// from the far end of a pipe, and it is bounded by the thing it describes.
constexpr int kMaxTerminalCells = 1000000;

// How long an unaccompanied ESC waits before it is delivered as Escape.
//
// ESC prefixes every escape sequence, so a lone one can only be told from the
// start of a longer one by a clock. The trade is symmetrical and both ends are
// real: too short and a link that splits Alt-<key> across two reads turns it
// into Escape followed by a stray letter; too long and Escape feels dead in a
// dialog. Named here rather than written into the decoder so that a test reads
// the shipped number instead of repeating it.
int escape_flush_ms();

// Everything the bytes an image tier puts on the wire are a function of.
//
// present() re-encoded every placement on every frame that carried any cell
// damage, because compositor.cpp calls it whenever the damage region is
// non-empty -- so a clock ticking in a corner re-encoded every picture on
// the screen. Measured on a 40x12-cell placement against the release
// library, best of twenty:
//
//     one flat colour       3.6 -   4.6 ms      339 bytes
//     a line chart          4.8 -   6.5 ms    3 234 bytes
//     a smooth gradient   146   - 180   ms   15 795 bytes
//
// against design.md section 11's 16 ms local frame budget, so a
// photographic placement was roughly ten times the whole budget per frame
// and a flat one about a quarter of it, for pictures that had not changed.
//
// An encode is a pure function of its inputs, so the answer is to remember
// it, and the whole risk is in the key: one short of a field serves a STALE
// picture, which is worse than the cost it saves. Each field is one input
// of that function, and each is here for a reason rather than for safety:
//
//   key      CellImage::key, the pixmap's own identity. Two placements
//            carrying different pixels never share one, which is the
//            property the kitty upload cache in cell.h already rests on.
//   source   the rectangle of the image ACTUALLY encoded. Sixel has no
//            source-rectangle mechanism, so a clipped placement encodes
//            cropped pixels under the unchanged image identity -- exactly
//            the poisoning the comment beside that branch used to say could
//            not happen here, on the grounds that nothing cached.
//   extent   the placement's size in cells. iTerm2 states it on the wire,
//            so it is part of the bytes there. Sixel's bytes do not depend
//            on it and it is in the key anyway: one key shape for both
//            tiers costs sixel a re-encode of a picture somebody resized,
//            and a key exactly right for one tier and nearly right for the
//            other is how a field comes to be dropped from both.
//   drawn    the size the picture was drawn at, in the grid's pixels. One
//            pixmap drawn at two sizes is two pictures on the wire.
//   cell_px  the terminal's cell, which for_terminal() scales by. It is NOT
//            fixed for the life of a backend: a font-size change in the
//            terminal moves it, the answer arrives as an ordinary CSI in
//            dispatch_csi(), and the kitty upload cache is cleared there
//            for precisely this reason. Keying on it means this cache needs
//            no such site -- a stale entry cannot be reached rather than
//            being deleted by somebody remembering to.
//   font_px  this build's cell, the other half of that ratio. for_terminal()
//            is the quotient of the two and returns its argument unchanged
//            when they agree, so neither one alone says what it will do.
//   mode     which encoder produced the bytes. A backend negotiates its tier
//            once and never changes it, so this one is defensive rather than
//            load-bearing, and is here so the key states what the function
//            depends on rather than what today's call sites happen to reach.
struct ImageEncodeKey {
	quint64 key = 0;
	QRect   source;
	QSize   extent;
	QSize   drawn;
	QSize   cell_px;
	QSize   font_px;
	int     mode = 0;
	bool operator==(const ImageEncodeKey &o) const {
		return key == o.key && source == o.source && extent == o.extent
		    && drawn == o.drawn
		    && cell_px == o.cell_px && font_px == o.font_px && mode == o.mode;
	}
};

inline size_t qHash(const ImageEncodeKey &k, size_t seed = 0) {
	return Qtty::hash_multi(seed, k.key, k.source, k.extent, k.drawn, k.cell_px,
	                        k.font_px, k.mode);
}

class AnsiBackend : public QObject, public ITerminalBackend,
                    public IGraphicsOutput {
public:
	AnsiBackend();
	~AnsiBackend() override;

	Capabilities capabilities() const override;
	QSize size() const override;
	void present(const CellBuffer &frame, const QRegion &damage) override;
	void set_cursor(std::optional<QPoint> cell, CursorShape shape) override;
	void set_title(const QString &title) override;
	// Setting the sink drains whatever is already buffered, because the
	// constructor may have put TYPE-AHEAD there -- keys pressed before the
	// program drew. decode_one() keeps the buffer while there is no sink, so
	// this is where it is read.
	void set_event_sink(ITerminalEventSink *s) override {
		sink_ = s;
		decode_pending();
		deliver_move();
		// Type-ahead can be a bare Escape too, and until the sink existed
		// there was nobody to deliver it to. Without this the one key a user
		// presses to back out of a program that is still starting is the one
		// key that waits for ever.
		arm_escape_timer();
	}
	// Ring the terminal's bell. Written only to a terminal and only while
	// this backend has it, which is write_clipboard()'s gate rather than a
	// new one -- see the definition for both halves.
	void bell() override;
	void suspend() override;
	void resume() override;
	int handovers() const override { return handovers_; }
	void forget_screen() override { shown_.reset(); }
	bool audio_available() const override;
	int audio_open(int rate, int channels) override;
	qint64 audio_write(int stream, const QByteArray &pcm) override;
	void audio_close(int stream) override;
	void audio_sync_next_frame(int stream, qint64 sample) override;
	bool notifications_available() const override;
	bool notify(const Notification &n) override;
	// What the settle policy still owes the screen -- see the definition,
	// which mirrors present()'s own tier guards rather than restating them.
	int deferred_ms() const override;
	bool set_key_releases(bool on) override;
	bool set_pointer_motion(bool on) override;
	int behind_ms() const override;

	// IGraphicsOutput (section 5.7): pixel tiers for capable terminals.
	void present_pixels(const QImage &frame, const QRegion &cell_region) override;
	void present_overlay(int id, const QImage &rgba, QPoint cell, int z) override;

	// qtty's pixel units into the terminal's, for anything about to go on
	// the wire. Named rather than local because both functions that transmit
	// an image need it and only one of them used to have it.
	// `drawn` is the size the image stands for in the grid's pixels, its
	// own where nothing says otherwise.
	QImage for_terminal(const QImage &img, const QSize &drawn = QSize()) const;
	QSize  size_for_terminal(const QSize &img, const QSize &drawn) const;
	// The same for a kitty placement, which is never enlarged here: the
	// terminal stretches it over its cells.
	QImage for_kitty(const QImage &img, const QSize &drawn) const;
	QSize  kitty_size(const QSize &img, const QSize &drawn) const;
	void clear_overlay(int id) override;

	// ---- the clipboard going OUT (OSC 52) ---------------------------------
	//
	// Which of the terminal's selections a copy lands in. xterm's ctlseqs
	// allows c p q s and the eight cut buffers; these are the two an
	// application means, and they are not interchangeable -- PRIMARY is what
	// a middle click pastes, so writing it turns a copy into an edit of
	// something the user did not ask about.
	enum class Selection { Clipboard, Primary };

	// Put `text` in the terminal's selection. False when nothing was written,
	// which is a real answer rather than a formality: it is returned for a
	// stream that is not a terminal, for a terminal that has been suspended,
	// and for text past clipboard_limit(). There is NO third state -- a copy
	// is written whole or not at all, because a truncated one the caller
	// believes went out is worse than a refused one.
	//
	// Applications need not call it. AnsiBackend watches QClipboard, so an
	// ordinary QClipboard::setText() reaches the terminal on its own; this is
	// for a caller that wants to name the selection, which Qt cannot express
	// under the offscreen platform qtty pins.
	bool write_clipboard(const QString &text,
	                     Selection sel = Selection::Clipboard);

	// The largest copy qtty will put on the wire, in bytes of UTF-8. Public
	// so an application can ask before it offers the user a Copy that cannot
	// work, and so a test reads the shipped bound rather than repeating it.
	static int clipboard_limit();
	// The inbound counterpart, for the check that asserts the refusal.
	static int paste_limit();

	// How many encoded placements the tier cache is holding. Public for
	// the suite, which asserts the BOUND rather than inferring it: the
	// cache must hold what the last frame drew and nothing it has stopped
	// drawing, or a program that shows one picture an hour accumulates an
	// 80 KB entry per picture it has ever shown. That has an exact answer,
	// and a duration is the wrong instrument for a question that does.
	int cached_images() const { return image_bytes_.size(); }

private:
	// HOW FAR BEHIND THE TERMINAL IS, by asking: a frame ends in DSR (CSI 5 n),
	// which every terminal answers once it has got that far. One question at a
	// time, at most ten a second, and only of a terminal that answered the
	// startup query. What an answer usually takes is the link's own distance
	// and not a queue, so it is taken off: usual_ms_ is the quickest seen,
	// drifting up slowly in case the route itself has changed.
	void ask_if_there(QByteArray &out);
	void take_there_answer();
	void learn_usual();
	qint64 read_at_ = 0;                  // when input was last read
	qint64 caps_asked_ = -1;              // when the startup query went out
	void drain_there_answer();
	void drain_caps_answer();
	void deliver_typed_ahead();
	QByteArray typed_ahead_;              // before suspend(), kept for resume()
	static constexpr int kAskEveryMs = 100, kBehindMs = 100, kLostMs = 2000;
	bool there_asked_ = false, there_answers_ = false;
	bool there_doubt_ = false;            // one given up may still be answered
	int there_unanswered_ = 0;            // in a row, past kLostMs
	qint64 there_since_ = -kAskEveryMs;
	int usual_ms_ = -1;                   // nothing has been answered yet
	// The pointer's last move, held while more input is waiting: only where it
	// has come to is worth anybody's time.
	std::optional<MouseEvent> moved_to_;
	void deliver_move();
	void read_input();
	// The pending-Escape window (section 5.1). arm_ starts it only when
	// pending_ holds exactly one ESC and nothing else; flush_ delivers the
	// Escape if that is still true when it expires. Any byte arriving in
	// between stops it, because bytes decide what the clock was guessing at.
	void arm_escape_timer();
	void flush_lone_escape();
	// Connects QClipboard to write_clipboard(), so an ordinary
	// QClipboard::setText() reaches the terminal without the application
	// knowing a backend exists. Called once, from the constructor.
	void watch_clipboard();
	QTimer *escape_timer_ = nullptr;
	bool cut_at_escape() const;
	bool decode_one();                    // one event from pending_ -> sink
	void decode_pending();                // all of them
	int decoding_at_ = -1;                // the loop level that is doing so
	QTimer *held_up_timer_ = nullptr;
	// A complete CSI at the head of pending_, or -1 if more bytes are needed.
	// Fills the private prefix, the numeric parameters and the final byte.
	int parse_csi(QByteArray &prefix, QVector<int> &params, QByteArray &inter,
	              char &final) const;
	// Every value of every parameter of the CSI parse_csi() last read, the
	// sub-parameters included: `params` keeps only the first of each, and
	// the kitty protocol's event type (CSI 97;1:3u) and associated text
	// (CSI 97;2;65u, codepoints joined by ':') are in the rest. Filled by
	// parse_csi(), so mutable; read by dispatch_csi() straight after.
	mutable QVector<QVector<int>> csi_fields_;
	// The value at parameter `n`, sub-parameter `sub`, or `fallback`.
	int csi_field(int n, int sub, int fallback) const;
	// OSC, DCS, APC, PM and SOS all share one framing: ESC <opener> ... ST,
	// where ST is ESC \ or, for OSC, a bare BEL. Returns the length consumed,
	// -1 while it is still arriving. Nothing in here is ever a key.
	int parse_string_sequence() const;
	bool dispatch_csi(const QByteArray &prefix, const QVector<int> &params,
	                 const QByteArray &inter, char final);
	void read_winch();                    // SIGWINCH arrived down the self-pipe

	ITerminalEventSink *sink_ = nullptr;
	QSocketNotifier *notifier_ = nullptr;
	bool input_ended_ = false;            // and is not listened to again
	// Given up for a shell or an editor, which draws and reads there now.
	bool lent() const { return tty_out_ && !active_; }
	QSocketNotifier *winch_notifier_ = nullptr;
	QByteArray pending_;
	// Over the paste limit, and still inside the paste. Set when `paste_`
	// would pass kPasteMaxBytes, cleared at the next CSI 200~. Paste mode
	// is HELD while it is set rather than left, because leaving it would
	// decode the rest of the paste as keystrokes.
	bool paste_refused_ = false;
	QByteArray paste_;                   // accumulating between CSI 200~/201~
	bool in_paste_ = false;
	QSize cells_;
	Capabilities::GraphicsMode mode_;
	TermCaps caps_;                               // what the terminal answered
	ScrollSettle settle_;                         // section 5.7, sixel/iTerm2 only
	QElapsedTimer clock_;
	void query_geometry();                        // re-ask after a resize
	void query_colors();                          // re-ask after a handover
	// The ground as this backend reports it: the terminal's answer, or an
	// invalid QColor where it did not answer. Three sites spelled this
	// ternary out -- the constructor, capabilities() and nothing else that
	// needed to agree with them -- and the TerminalGround comment in
	// present() records what that costs: the next site copies the rule or
	// never learns there was one.
	QColor reported_fg() const;
	QColor reported_bg() const;
	// Hand the pair to the global store every colour conversion reads. It
	// was called once, from the constructor, while capabilities() recomputed
	// its own copy on every call -- so a ground that moved mid-run was
	// published to applications and withheld from Color::luminance(), which
	// section 6's contrast check runs on every emitted cell.
	void publish_ground();
	// Re-derive the negotiated answers from caps_, and say whether either
	// moved. They were computed ONCE, in the constructor, while scan_caps()
	// goes on setting the things they are computed from -- truecolor from
	// XTGETTCAP, kitty from its APC reply, sixel from DA1 -- so a reply that
	// arrives after collect_caps() returned was recorded and ignored. That
	// is not an exotic case: the fence is DA1 and the window is a READINESS
	// one, which is why scan_caps() documents itself as callable again "for
	// a reply that turns up during normal input".
	bool renegotiate();
	// And the palette, under the rule the constructor used to carry inline:
	// all sixteen or none of them. It had ONE caller and the arrival path had
	// none, so an OSC 4 reply that turned up mid-run was parsed into caps_
	// and published nowhere -- the same half-applied shape the ground had,
	// one store along in the same constructor.
	void publish_palette();
	bool sync_frames() const;                     // DEC 2026, confirmed only
	Capabilities::ColorDepth depth_;             // negotiated (section 6)
	// Whether this is the Linux console, which has no braille to draw.
	bool plain_dots_ = false;
	// The kitty upload-once cache, and the id the terminal holds each upload
	// under. One map rather than two, because minting the id and sending the
	// bytes are the same event: a key that is present is a picture the
	// terminal has, and its value is the only name either side has for it.
	//
	// Keyed on ImageEncodeKey and not on the pixmap's cacheKey, for the
	// reason image_bytes_ already is. A placeholder transmission carries
	// `c=<cols>,r=<rows>`, so the same pixmap at a new cell extent is
	// different bytes under the same cacheKey -- and the cache keyed on the
	// cacheKey alone served the old extent for ever, leaving the virtual
	// placement sized to a rectangle the placeholder cells had stopped
	// spanning.
	QHash<ImageEncodeKey, quint32> wire_id_;
	// The wire id is MINTED here rather than derived from the pixmap's
	// cacheKey, which is the fault this replaced. Qt's cacheKey is
	// ((classKey << 56) | (ser_no << 32) | detach_no), so the identity of a
	// pixmap lives in bits 32-55 and the low 32 bits are a per-object detach
	// counter. `quint32(key & 0xFFFFFF)` therefore kept none of it: measured
	// on Qt 6.8.2, three pixmaps built the way an application builds them --
	// QImage, fill(), QPixmap::fromImage -- came back 0x0000000300000002,
	// 0x0000000400000002 and 0x0000000500000002, all of them id 3. Two
	// pictures went out under one id, the second overwrote the first's data,
	// and both placements then showed the same picture.
	//
	// Dense and RECYCLED rather than merely monotonic, because the id is not
	// free-form: compose_kitty_placeholders() carries the low 24 bits in a
	// cell's foreground colour and the top byte as a diacritic, and there
	// are only KITTY_DIACRITIC_COUNT of those -- so an id that climbs for
	// ever eventually reaches a value the placeholder cells cannot spell,
	// and the composer skips the cell in silence. Recycling bounds the live
	// range by what is on the screen instead of by how long the program has
	// run. An id returns to the pool only once the terminal has been told to
	// free it, or once wire_id_ has been dropped wholesale -- in which case
	// the next a=T under that id replaces what the terminal still holds,
	// which is what a re-upload wants anyway.
	QList<quint32> free_wire_ids_;
	quint32 next_wire_id_ = 1;
	// The id for an upload identity, minting one when this is the first
	// sighting. `minted` says which happened, because that is exactly the
	// question the caller answers by sending the bytes or not.
	quint32 wire_id_for(const ImageEncodeKey &ek, bool *minted);
	// Everything uploaded forgotten at once, the ids returned to the pool.
	void forget_uploads();
	// Which sequence a notification goes out in, and the ones sent whose
	// click somebody asked to hear of, by the id on the wire. The oldest
	// goes past kMaxClicks: a terminal need not say when one is dismissed.
	enum class NotifyBy { Nothing, Osc99, Osc777, Osc9 };
	NotifyBy notify_by() const;
	bool take_notification_report(const QByteArray &osc);
	static constexpr int kMaxClicks = 64;
	QVector<std::pair<QByteArray, std::function<void()>>> notify_clicks_;
	quint32 notify_serial_ = 0;
	// What each kitty placement of the last frame showed, where frame edits
	// are on (TermCaps::kitty_frames): the cells it covered, the identity it
	// was uploaded under, its wire id, and the pixels the terminal holds for
	// it. A picture minted at the same cells and the same stored size,
	// whose predecessor this frame no longer shows, takes over that id and
	// goes out as the rectangle that changed. Only the last frame's, so it
	// holds one copy per picture on the screen and no more.
	struct KittySlot {
		QRect cells;
		ImageEncodeKey key;
		quint32 id = 0;
		QImage stored;
	};
	QVector<KittySlot> kitty_slots_;
	// The overlays the terminal holds, by overlay id: which picture, and
	// where it is placed, if it still is. Zero is no picture's cacheKey().
	struct SentOverlay {
		qint64 picture = 0;
		QPoint cell;
		int z = 0;
		bool placed = false;
	};
	QHash<int, SentOverlay> sent_overlays_;
	// Pacing by the terminal's answers (8.813). Pictures and edits go out
	// without q=2 where the terminal answered the graphics query, so it
	// answers each once it has decoded it; while kMaxAwaiting are
	// unanswered a frame's new pictures are held -- the last one at those
	// cells stays -- rather than queued, and the link and the terminal's
	// decoder set the rate. Counted by wire id, as the answers name them.
	// Held only once the terminal has answered a picture at all, so the
	// first round trip goes unpaced and a silent terminal is never held.
	static constexpr int kMaxAwaiting = 2;
	// Unanswered this long, they are taken as lost. A terminal that has
	// never answered one is not waited for again. Above 2 s because BeerSSH
	// holds input, answers included, for up to 2 s behind a media `a=at`.
	static constexpr int kAnswerWaitMs = 4000;
	// The image ids caps_query() asks under; no picture is minted with one.
	static constexpr quint32 kFirstQueryId = 31, kLastQueryId = 35;
	QHash<quint32, int> awaiting_;
	int awaiting_count_ = 0;
	qint64 awaiting_since_ = 0;
	bool answered_any_ = false;
	bool pace_off_ = false;
	// A frame held a picture back, so the screen is owed one: deferred_ms()
	// says so, and the frame loop's idle tick presents again.
	bool pictures_owed_ = false;
	bool pacing() const;
	// Sound (project.md 8.816). Each stream's clock is anchored when its
	// first PCM goes out and again after it ran dry, so `sent` against the
	// time since then says how far ahead of the ear it is; a write takes no
	// more than kAudioAheadMs of it, the terminal holding at most 2 s.
	struct AudioStream {
		int rate = 0, channels = 0;
		qint64 sent = 0;                 // frames
		qint64 anchor_ms = -1;           // when frame `anchor_frames` was due
		qint64 anchor_frames = 0;
	};
	static constexpr int kAudioAheadMs = 1000;
	QHash<int, AudioStream> audio_;
	// The terminal's forwarded socket, once connected; -1 before it and
	// after it failed, when sound goes in the terminal stream instead.
	int audio_fd_ = -1;
	bool audio_socket_failed_ = false;
	QByteArray audio_pending_;           // socket bytes the kernel has not taken
	int audio_at_stream_ = 0;            // audio_sync_next_frame(), until a frame
	qint64 audio_at_sample_ = 0;
	bool audio_connect();
	void audio_send(int type, int stream, qint64 sample, const QByteArray &payload);
	void audio_flush();
	void audio_fall_back();
	void note_awaiting(quint32 id);
	// Pixels of `rgba` for picture `id` put in shared memory, where the
	// terminal reads it (TermCaps::kitty_shared), the picture is worth it and
	// its answer will say it was read; its name, or empty to send the pixels
	// themselves. Kept until then: the terminal removes what it reads, and
	// what it never read is this backend's to remove.
	static constexpr qsizetype kShareFrom = 32 * 1024;
	QByteArray share_picture(quint32 id, const QImage &rgba, bool pace);
	bool drop_shared(quint32 id);
	void drop_all_shared();
	QVector<std::pair<quint32, QByteArray>> shared_;
	void expire_awaiting();
	// An answer to a picture this backend is waiting on, consumed; false
	// for anything else, which goes on to the capability parser.
	bool take_picture_answer(const QByteArray &apc);
	// Everything half-decoded, dropped together because a handover makes
	// all of it unfinishable at once: the remainder of a sequence and the
	// close of a paste are both bytes the shell had the terminal for. One
	// function rather than a list at each of the two handover routes, so a
	// buffer added later is covered by being added here rather than by
	// somebody remembering two call sites.
	void forget_partial_input();
	// The bytes each sixel or iTerm2 placement last put on the wire, under
	// everything they are a function of. Pruned at the end of every frame
	// that painted pixels, so it is bounded by what is on the screen
	// rather than by how long the program has run -- present() says why
	// the pruning sits where it does.
	QHash<ImageEncodeKey, QByteArray> image_bytes_;
	// Gathered in one place because the two tiers must agree about it: a
	// field added to one call site and not the other is a cache that is
	// complete for sixel and stale for iTerm2.
	ImageEncodeKey image_key(quint64 key, const QRect &source,
	                         const QSize &extent,
	                         const QSize &drawn = QSize()) const;
	// Least-recently-referenced first. The cache above is upload-ONCE and
	// was also upload-forever: see retire_uploads().
	QList<ImageEncodeKey> upload_order_;
	// The identities THIS frame uploaded or re-used, gathered by present()
	// as it walks the placements rather than recomputed here from
	// frame.images. Recomputing them would mean restating each tier's source
	// and extent at a second site, which is the drift image_key() exists to
	// prevent -- and getting it wrong here does not serve a stale picture,
	// it frees one that is on the screen.
	void retire_uploads(const QVector<ImageEncodeKey> &live, QByteArray &out);
	// The pixel frame's size when the kitty path last ran. A resize changes
	// the tile grid, so the placements from the old one would linger at
	// positions that no longer mean anything -- the only case where the
	// whole screen has to be delete_all'd rather than replaced tile by tile.
	QSize last_pixel_size_;
	// Everything qtty puts on the wire goes through here, and the result is
	// READ. Named rather than left as eight fwrite/fflush pairs because the
	// checking is the point: the comment beside signal(SIGPIPE, SIG_IGN)
	// promised every write already checked, and not one of them did.
	void write_out(const QByteArray &bytes);
	// The far end has gone. Says what read_input() says for EOF on the way
	// in, and says it once.
	void terminal_gone();
	bool gone_ = false;                  // the sink has been told
	// The constructor's resume() has already read the size and is about to
	// send a capability query carrying the geometry request; a later one has
	// neither, and may be coming back to a terminal that has been resized.
	bool first_resume_ = true;
	// The title sequence last put on the terminal, ready to send again: a
	// handover pops the title stack, and the only thing that knows what was
	// there is the backend that put it there.
	QByteArray last_title_;
	// Handovers this backend has already acted on. Per instance, because the
	// nudge that carries them is process-wide and every live backend gets it.
	int seen_handovers_ = 0;
	// This backend's own handovers, for whoever holds a copy of the screen.
	// Bumped on both routes into a resume, which are not the same code path.
	int handovers_ = 0;
	// The cursor sequence the terminal was last given, or empty when anything
	// since could have moved it. Compared before writing, so an idle program
	// puts nothing on the wire.
	QByteArray last_cursor_;
	// Whether the last frame put any kitty placements on the screen, so that
	// the frame which stops carrying a picture is the one that clears it.
	bool kitty_placed_ = false;
	// The cells this backend last wrote, as the terminal holds them, and the
	// handover count they were written under. A frame writes only the cells
	// that differ from these, whatever damage it was handed: a damage region
	// says what the APPLICATION changed, and a picture changing marks every
	// cell under it although on kitty those cells are the same blanks each
	// time -- measured by BeerSSH as 31 rows of spaces rewritten per frame
	// of example/raster. Empty when nothing is known: the first frame, after
	// a handover, and after a sixel or iTerm2 frame, whose pixels sit in the
	// cells and are taken away only by writing those cells again.
	std::optional<CellBuffer> shown_;
	int shown_handovers_ = 0;

	bool raw_ok_ = false;
	bool tty_out_ = false;               // stdout is a terminal
	bool active_ = false;
	termios saved_{};
};

} // namespace Qtty
