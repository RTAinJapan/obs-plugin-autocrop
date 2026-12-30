// クロップ前の映像で、四辺の境目を拡大して見せるウインドウ。
#pragma once

#include "detect.hpp"
#include "grabber.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QImage>
#include <QLabel>
#include <QWidget>

#include <array>
#include <functional>

class ZoomPane;
class Overview;

class ZoomWindow : public QWidget {
public:
	// change(side, delta): その辺のクロップ値を delta だけ増減する
	ZoomWindow(QWidget *parent, std::function<void(autocrop::Side, int)> change);

	void setFrame(FramePtr frame, const autocrop::Rect &rect);
	void setRect(const autocrop::Rect &rect);
	void setUnsure(uint8_t sides);
	// 各辺で、境目が一番見やすい位置へ動かす
	void autoPosition();

	std::function<void()> onVisibleChanged;

protected:
	void showEvent(QShowEvent *event) override;
	void hideEvent(QHideEvent *event) override;

private:
	friend class ZoomPane;
	friend class Overview;

	void refresh();

	std::function<void(autocrop::Side, int)> change_;
	FramePtr frame_;
	QImage image_;    // frame_ のメモリをそのまま参照する
	QImage adjusted_; // 「暗い部分を明るく」を反映したもの
	autocrop::Rect rect_;
	uint8_t unsure_ = 0;
	bool positioned_ = false;

	std::array<ZoomPane *, 4> panes_{};
	Overview *overview_ = nullptr;
	QComboBox *zoom_ = nullptr;
	QCheckBox *brighten_ = nullptr;
};
