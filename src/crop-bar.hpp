// フィルタ画面に差し込む「自動クロップ」の操作欄。
#pragma once

#include "detect.hpp"
#include "grabber.hpp"

#include <obs.hpp>

#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

class ZoomWindow;

class CropBar : public QWidget {
public:
	// フィルタ画面でなければ、または想定した部品が無ければ何もしない
	static void install(QWidget *dialog);
	~CropBar() override;

	// OBS の終了やシーンコレクションの切り替えの前に、掴んでいるソースを全部放す
	void release();

private:
	struct Settings {
		bool relative = true;
		int left = 0, top = 0, right = 0, bottom = 0, cx = 0, cy = 0;
	};

	CropBar(QWidget *dialog, QListWidget *filters);

	void followSelection();
	void updateGrabber();
	void hideProbe();

	void startDetection();
	void stopDetection();
	void finishDetection(const autocrop::Result &result, int width, int height);
	void applyCandidate(size_t index);
	void nudge(autocrop::Side side, int delta);
	void restore();

	Settings readSettings() const;
	void writeSettings(const Settings &settings, bool reloadNow);
	autocrop::Rect currentRect() const;
	void applyRect(const autocrop::Rect &rect, bool reloadNow);

	void onFrame(FramePtr frame); // 描画スレッド
	void showFrame();
	void setStatus(const QString &message, bool warning = false);

	QPointer<QListWidget> filters_;
	QPushButton *detect_ = nullptr;
	QPushButton *next_ = nullptr;
	QPushButton *restore_ = nullptr;
	QPushButton *magnify_ = nullptr;
	QLabel *status_ = nullptr;
	ZoomWindow *zoom_ = nullptr;
	QTimer refresh_;
	QTimer reload_;
	QTimer timeout_;

	OBSWeakSourceAutoRelease crop_;
	std::unique_ptr<Grabber> grabber_;
	int width_ = 0, height_ = 0;

	std::optional<Settings> before_;
	std::vector<autocrop::Candidate> candidates_;
	size_t candidate_ = 0;

	// 描画スレッドと共有
	std::mutex mutex_;
	std::condition_variable wake_;
	std::deque<FramePtr> queue_;
	FramePtr latest_;
	bool detecting_ = false;
	bool cancel_ = false;
	bool wantsImage_ = false;
	bool posted_ = false;
	std::thread worker_;
};
