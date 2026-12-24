// example/raster -- an emulator-like screen in a Qtty::RasterWidget, steered
// with Qtty::KeyboardState. The same program is a window on a desktop and a
// picture on a terminal, drawn there as well as the terminal can draw it:
// real pixels on kitty, sixel or iTerm2; half blocks, quadrants, braille,
// shades or an ASCII ramp elsewhere, dithered into the terminal's colours.
//
//   raster [--tui | --gui] [IMAGE]
//
// Arrows move the square -- held, as a game reads them. T steps through the
// tiers, D through the dithers, S turns the sound off and on, Q or Escape
// quits. The line under the picture says which tier the terminal got,
// whether its key releases are real, and whether it plays sound: a low hum
// while the square moves, sent to the terminal through qtty/audio.h where
// the terminal plays it (BeerSSH does).
#include <QtWidgets>
#include <qtty/qtty.h>
#include <unistd.h>

namespace {

// The "emulator": a 256x240 frame, made sixty times a second, as a console
// core hands its frames over. Scaling, letterbox and the frame itself are
// the program's, in paintEvent(), exactly as on a desktop.
class Screen : public Qtty::RasterWidget {
public:
	explicit Screen(const QImage &backdrop) : backdrop_(backdrop) {
		setFocusPolicy(Qt::StrongFocus);
		keys_ = new Qtty::KeyboardState(this);
		auto *tick = new QTimer(this);
		QObject::connect(tick, &QTimer::timeout, this, [this] { step(); });
		tick->start(16);
		step();
	}

	~Screen() override {
		if (stream_) Qtty::audio_close(stream_);
	}

	QSize sizeHint() const override { return QSize(512, 480); }
	const Qtty::KeyboardState &keys() const { return *keys_; }
	bool has_sound() const { return stream_ != 0; }
	bool sound_on() const { return sound_; }
	void toggle_sound() { sound_ = !sound_; }

protected:
	void paintEvent(QPaintEvent *) override {
		QPainter p(this);
		p.fillRect(rect(), Qt::black);
		// The largest whole multiple that fits, else as large as fits.
		const QSize f = frame_.size();
		int k = qMin(width() / f.width(), height() / f.height());
		QSize at = k >= 1 ? f * k : f.scaled(size(), Qt::KeepAspectRatio);
		QRect r(QPoint(0, 0), at);
		r.moveCenter(rect().center());
		p.drawImage(r, frame_);
	}

private:
	void step() {
		const int speed = 2;
		if (keys_->is_down(Qt::Key_Left)) x_ -= speed;
		if (keys_->is_down(Qt::Key_Right)) x_ += speed;
		if (keys_->is_down(Qt::Key_Up)) y_ -= speed;
		if (keys_->is_down(Qt::Key_Down)) y_ += speed;
		x_ = qBound(0, x_, 256 - 24);
		y_ = qBound(0, y_, 240 - 24);
		++t_;
		hum(keys_->is_down(Qt::Key_Left) || keys_->is_down(Qt::Key_Right)
		    || keys_->is_down(Qt::Key_Up) || keys_->is_down(Qt::Key_Down));

		QImage img(256, 240, QImage::Format_RGB32);
		QPainter p(&img);
		if (!backdrop_.isNull()) {
			p.drawImage(img.rect(), backdrop_);
		} else {
			QLinearGradient sky(0, 0, 0, 180);
			sky.setColorAt(0, QColor(40, 80, 200));
			sky.setColorAt(1, QColor(150, 200, 255));
			p.fillRect(0, 0, 256, 180, sky);
			p.setBrush(QColor(255, 220, 60));
			p.setPen(Qt::NoPen);
			p.drawEllipse(QPoint(200, 40), 18, 18);
			p.setBrush(Qt::white);
			for (int i = 0; i < 3; ++i) {
				const int cx = (t_ / (2 + i) + i * 90) % 300 - 30;
				p.drawEllipse(QPoint(cx, 30 + i * 25), 22, 9);
			}
			p.fillRect(0, 180, 256, 60, QColor(200, 76, 12));
			p.fillRect(0, 180, 256, 6, QColor(0, 168, 0));
		}
		p.fillRect(x_, y_, 24, 24, QColor(220, 30, 60));
		p.fillRect(x_ + 6, y_ + 6, 4, 4, Qt::white);
		p.fillRect(x_ + 14, y_ + 6, 4, 4, Qt::white);
		p.end();
		frame_ = img;
		update();
	}

	// One tick of sound, as an emulator's core hands its samples over: a
	// square wave whose pitch follows the square's height while it moves,
	// silence otherwise. Offered with whatever the last tick left, and
	// audio_write() takes what it will -- about a second ahead at most.
	void hum(bool moving) {
		// Opened on the first tick that finds the terminal playing sound,
		// not in the constructor: the window is built before exec() takes
		// the terminal, and until then nothing has answered. Mono at 48 kHz;
		// never on a desktop, where this program has no sound.
		if (!asked_ && Qtty::audio_available()) {
			asked_ = true;
			stream_ = Qtty::audio_open(48000, 1);
		}
		if (!stream_) return;
		const int frames = 48000 / 60;
		const int period = 48000 / (90 + (240 - y_));
		QByteArray tick(frames * 2, '\0');
		qint16 *s = reinterpret_cast<qint16 *>(tick.data());
		for (int i = 0; i < frames; ++i, ++phase_)
			s[i] = qint16(moving && sound_ ? ((phase_ / (period / 2)) % 2 ? 2500 : -2500) : 0);
		queue_ += tick;
		queue_.remove(0, int(Qtty::audio_write(stream_, queue_)));
		// A terminal that has stopped taking it: keep a second, not all.
		if (queue_.size() > 48000 * 2) queue_.remove(0, queue_.size() - 48000 * 2);
	}

	QImage backdrop_, frame_;
	Qtty::KeyboardState *keys_ = nullptr;
	int x_ = 116, y_ = 150, t_ = 0;
	int stream_ = 0;
	bool asked_ = false, sound_ = true;
	qint64 phase_ = 0;
	QByteArray queue_;
};

const char *tier_name(Qtty::RasterWidget::Tier t) {
	static const char *names[] = {"auto", "picture", "halfblock", "quadrant",
	                              "braille", "shade", "ascii"};
	return names[int(t)];
}

const char *dither_name(Qtty::RasterWidget::Dither d) {
	static const char *names[] = {"auto", "none", "ordered", "diffusion"};
	return names[int(d)];
}

class Window : public QWidget {
public:
	explicit Window(const QImage &backdrop) {
		auto *lay = new QVBoxLayout(this);
		lay->setContentsMargins(0, 0, 0, 0);
		lay->setSpacing(0);
		screen_ = new Screen(backdrop);
		status_ = new QLabel;
		// Wrapped, so the line never makes the window wider than an
		// 80-column terminal.
		status_->setWordWrap(true);
		lay->addWidget(screen_, 1);
		lay->addWidget(status_);
		screen_->installEventFilter(this);
		auto *say = new QTimer(this);
		QObject::connect(say, &QTimer::timeout, this, [this] { describe(); });
		say->start(250);
		describe();
		screen_->setFocus();
	}

protected:
	bool eventFilter(QObject *, QEvent *e) override {
		if (e->type() != QEvent::KeyPress) return false;
		auto *k = static_cast<QKeyEvent *>(e);
		const QString t = k->text().toLower();
		if (k->key() == Qt::Key_Escape || t == QStringLiteral("q")) {
			qApp->quit();
			return true;
		}
		if (t == QStringLiteral("t")) {
			screen_->set_tier(Qtty::RasterWidget::Tier((int(screen_->tier()) + 1) % 7));
			describe();
			return true;
		}
		if (t == QStringLiteral("s")) {
			screen_->toggle_sound();
			describe();
			return true;
		}
		if (t == QStringLiteral("d")) {
			screen_->set_dither(Qtty::RasterWidget::Dither((int(screen_->dither()) + 1) % 4));
			describe();
			return true;
		}
		return false;
	}

private:
	void describe() {
		status_->setText(QStringLiteral("tier %1 (asked %2)  dither %3  releases %4"
		                                "  sound %5  -- arrows, T, D, S, Q")
		                     .arg(QLatin1String(tier_name(screen_->tier_drawn())),
		                          QLatin1String(tier_name(screen_->tier())),
		                          QLatin1String(dither_name(screen_->dither())),
		                          QLatin1String(screen_->keys().releases_real()
		                                            ? "real" : "made up"),
		                          QLatin1String(!screen_->has_sound() ? "none"
		                                        : screen_->sound_on() ? "on" : "off")));
	}

	Screen *screen_ = nullptr;
	QLabel *status_ = nullptr;
};

bool want_tui(int argc, char **argv) {
	for (int i = 1; i < argc; ++i) {
		if (!qstrcmp(argv[i], "--tui")) return true;
		if (!qstrcmp(argv[i], "--gui")) return false;
	}
	const bool display = qEnvironmentVariableIsSet("WAYLAND_DISPLAY")
	                  || qEnvironmentVariableIsSet("DISPLAY");
	return !display && isatty(1);
}

} // namespace

int main(int argc, char **argv) {
	const bool tui = want_tui(argc, argv);
	if (tui) Qtty::prepare_environment();
	QApplication app(argc, argv);
	if (tui) Qtty::setup(app);
	if (tui) Qtty::fit_grid_to_terminal();

	QImage backdrop;
	for (int i = 1; i < argc; ++i)
		if (argv[i][0] != '-') backdrop = QImage(QString::fromLocal8Bit(argv[i]));

	Window win(backdrop);
	if (qEnvironmentVariableIsSet("QTTY_SMOKE"))
		QTimer::singleShot(300, &app, &QCoreApplication::quit);
	if (tui) return Qtty::exec(app, win);
	win.resize(win.sizeHint());
	win.show();
	return app.exec();
}
