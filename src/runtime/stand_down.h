// qtty/src/runtime/stand_down.h -- a feature that gives way when it costs too
// much, and comes back.
//
// Whatever a person did not ask for by name -- a highlight that follows the
// pointer, a tool tip -- is worth nothing if the program answers its keys
// later for it (project.md 8.857). So such a feature reports what each use of
// it cost, and is told to stop: at once where the cost is one a person sees,
// and at the third in a row where it is merely slow. It is tried again after
// ten seconds, and twice as long after each time it fails, to five minutes.
//
// No clock of its own, so that a test can say what time it is.
#pragma once

#include <QtGlobal>

namespace Qtty {

class StandDown {
public:
	static constexpr int kSeenMs = 150, kSlowMs = 50, kSlowInARow = 3;
	static constexpr int kFirstWaitMs = 10 * 1000, kLastWaitMs = 300 * 1000;
	// Working this long after coming back, the wait starts over.
	static constexpr int kWellMs = 60 * 1000;

	bool up() const { return up_; }
	int wait_ms() const { return wait_; }

	// One use, and how long it held everything else up. True when that ends
	// it: the caller then turns the feature off and calls retry() later.
	bool cost(int ms, qint64 now) {
		if (!up_) return false;
		if (ms < kSlowMs) {
			slow_ = 0;
			if (now - since_ >= kWellMs) next_ = kFirstWaitMs;
			return false;
		}
		if (ms < kSeenMs && ++slow_ < kSlowInARow) return false;
		up_ = false;
		slow_ = 0;
		wait_ = next_;
		next_ = qMin(next_ * 2, kLastWaitMs);
		return true;
	}
	void retry(qint64 now) {
		up_ = true;
		slow_ = 0;
		since_ = now;
	}

private:
	bool up_ = true;
	int slow_ = 0, wait_ = 0, next_ = kFirstWaitMs;
	qint64 since_ = 0;
};

} // namespace Qtty
