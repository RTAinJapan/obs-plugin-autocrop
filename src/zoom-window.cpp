#include "zoom-window.hpp"

#include <obs-module.h>

#include <QApplication>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

using namespace autocrop;

namespace {

const QColor lineColor(255, 64, 160);
const QColor cutColor(255, 64, 160, 70);
const QColor warnColor(255, 176, 32);

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

bool isVertical(Side side)
{
	return side == SideLeft || side == SideRight;
}

const char *sideKey(Side side)
{
	switch (side) {
	case SideLeft:
		return "Left";
	case SideTop:
		return "Top";
	case SideRight:
		return "Right";
	default:
		return "Bottom";
	}
}

int boundary(const Rect &rect, Side side)
{
	switch (side) {
	case SideLeft:
		return rect.left;
	case SideTop:
		return rect.top;
	case SideRight:
		return rect.right;
	default:
		return rect.bottom;
	}
}

} // namespace

// ---------------------------------------------------------------------------
// 1 辺分の拡大表示。境目を常に中央に置き、切り取られる側に色を付ける。
// ---------------------------------------------------------------------------

class ZoomPane : public QWidget {
public:
	ZoomPane(ZoomWindow *owner, Side side) : QWidget(owner), owner_(owner), side_(side)
	{
		setMinimumSize(200, 170);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		setCursor(isVertical(side) ? Qt::SizeVerCursor : Qt::SizeHorCursor);
		setToolTip(text("Zoom.PaneTip"));
	}

	Side side() const { return side_; }
	double along() const { return along_; }
	void setAlong(double value)
	{
		along_ = value;
		update();
	}

	// 画面に映っている範囲（元の映像の座標）
	QRectF region() const
	{
		const double zoom = scale();
		const double w = width() / zoom, h = height() / zoom;
		const double edge = boundary(owner_->rect_, side_);
		return isVertical(side_) ? QRectF(edge - w / 2, along_ - h / 2, w, h)
					 : QRectF(along_ - w / 2, edge - h / 2, w, h);
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor(58, 58, 62));
		if (!owner_->adjusted_.isNull()) {
			p.save();
			p.setClipRect(rect());
			const QRectF r = region();
			const double zoom = scale();
			p.translate(-r.left() * zoom, -r.top() * zoom);
			p.scale(zoom, zoom);
			// 見えている範囲だけを描く
			const QRect part =
				r.toAlignedRect().adjusted(-1, -1, 1, 1).intersected(owner_->adjusted_.rect());
			p.drawImage(part.topLeft(), owner_->adjusted_, part);
			p.restore();
		}

		QRect cut = rect();
		const int cx = width() / 2, cy = height() / 2;
		switch (side_) {
		case SideLeft:
			cut.setRight(cx - 1);
			break;
		case SideRight:
			cut.setLeft(cx);
			break;
		case SideTop:
			cut.setBottom(cy - 1);
			break;
		default:
			cut.setTop(cy);
			break;
		}
		p.fillRect(cut, cutColor);
		// 境目の線は切り取られる側に引き、残す側の画素を隠さない
		QRect line = cut;
		if (side_ == SideLeft)
			line.setLeft(line.right() - 1);
		else if (side_ == SideRight)
			line.setRight(line.left() + 1);
		else if (side_ == SideTop)
			line.setTop(line.bottom() - 1);
		else
			line.setBottom(line.top() + 1);
		p.fillRect(line, lineColor);

		if (owner_->unsure_ & side_) {
			p.setPen(QPen(warnColor, 3));
			p.drawRect(rect().adjusted(1, 1, -2, -2));
		}
	}

	void wheelEvent(QWheelEvent *event) override
	{
		// ノッチの細かいマウスやタッチパッドでは、1 段分たまるまで待つ
		wheel_ += event->angleDelta().y() ? event->angleDelta().y() : event->angleDelta().x();
		const int steps = wheel_ / 120;
		wheel_ -= steps * 120;
		if (steps)
			owner_->change_(side_, steps * (event->modifiers() & Qt::ControlModifier ? 10 : 1));
		event->accept();
	}

	void mousePressEvent(QMouseEvent *event) override { drag_ = event->position(); }

	void mouseMoveEvent(QMouseEvent *event) override
	{
		if (!(event->buttons() & Qt::LeftButton) || owner_->image_.isNull())
			return;
		const QPointF moved = event->position() - drag_;
		drag_ = event->position();
		const double limit = isVertical(side_) ? owner_->image_.height() : owner_->image_.width();
		along_ = std::clamp(along_ - (isVertical(side_) ? moved.y() : moved.x()) / scale(), 0.0, limit);
		owner_->refresh();
	}

private:
	double scale() const { return owner_->zoom_->currentData().toInt(); }

	ZoomWindow *owner_;
	Side side_;
	double along_ = 0;
	int wheel_ = 0;
	QPointF drag_;
};

// 全体の縮小表示。残す範囲と、拡大している 4 か所の位置を示す。
class Overview : public QWidget {
public:
	explicit Overview(ZoomWindow *owner) : QWidget(owner), owner_(owner)
	{
		setMinimumSize(200, 113);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		const QImage &image = owner_->adjusted_;
		if (image.isNull())
			return;
		QPainter p(this);
		const QSizeF size = QSizeF(image.size()).scaled(QSizeF(this->size()), Qt::KeepAspectRatio);
		const QRectF area(QPointF((width() - size.width()) / 2, (height() - size.height()) / 2), size);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(area, image);
		const double k = size.width() / image.width();
		auto map = [&](const QRectF &r) {
			return QRectF(area.left() + r.left() * k, area.top() + r.top() * k, r.width() * k,
				      r.height() * k);
		};
		const Rect &rect = owner_->rect_;
		p.setPen(QPen(lineColor, 1));
		p.drawRect(map(QRectF(rect.left, rect.top, rect.width(), rect.height())));
		p.setPen(QPen(Qt::white, 1));
		for (ZoomPane *pane : owner_->panes_)
			p.drawRect(map(pane->region()).intersected(area.adjusted(0, 0, -1, -1)));
	}

private:
	ZoomWindow *owner_;
};

// ---------------------------------------------------------------------------

ZoomWindow::ZoomWindow(QWidget *parent, std::function<void(Side, int)> change)
	: QWidget(parent, Qt::Tool),
	  change_(std::move(change))
{
	setWindowTitle(text("Zoom.Title"));
	resize(940, 700);

	zoom_ = new QComboBox(this);
	for (int factor : {4, 8, 16, 32})
		zoom_->addItem(text("Zoom.Factor").arg(factor), factor);
	zoom_->setCurrentIndex(1);
	brighten_ = new QCheckBox(text("Zoom.Brighten"), this);
	brighten_->setToolTip(text("Zoom.BrightenTip"));
	auto *position = new QPushButton(text("Zoom.AutoPosition"), this);
	position->setToolTip(text("Zoom.AutoPositionTip"));
	position->setAutoDefault(false);

	auto *grid = new QGridLayout(this);
	auto addPane = [&](Side side, int index, int row, int column) {
		auto *pane = new ZoomPane(this, side);
		panes_[index] = pane;
		auto *label = new QLabel(this);
		label->setObjectName(QStringLiteral("value%1").arg(int(side)));
		auto *minus = new QPushButton(QStringLiteral("−1"), this);
		auto *plus = new QPushButton(QStringLiteral("+1"), this);
		auto *bar = new QHBoxLayout;
		bar->addWidget(label, 1);
		for (QPushButton *button : {minus, plus}) {
			button->setAutoDefault(false);
			button->setAutoRepeat(true);
			button->setFixedWidth(48);
			button->setToolTip(text(button == minus ? "Zoom.MinusTip" : "Zoom.PlusTip"));
			const int step = button == minus ? -1 : 1;
			connect(button, &QPushButton::clicked, this, [this, side, step]() {
				const bool large = QApplication::keyboardModifiers() & Qt::ControlModifier;
				change_(side, large ? step * 10 : step);
			});
			bar->addWidget(button);
		}
		auto *cell = new QVBoxLayout;
		cell->addLayout(bar);
		cell->addWidget(pane, 1);
		grid->addLayout(cell, row, column);
	};
	addPane(SideTop, 0, 0, 1);
	addPane(SideLeft, 1, 1, 0);
	addPane(SideRight, 2, 1, 2);
	addPane(SideBottom, 3, 2, 1);

	overview_ = new Overview(this);
	auto *controls = new QHBoxLayout;
	controls->addWidget(zoom_);
	controls->addWidget(brighten_);
	controls->addWidget(position);
	auto *center = new QVBoxLayout;
	center->addWidget(overview_, 1);
	center->addLayout(controls);
	grid->addLayout(center, 1, 1);

	auto *help = new QLabel(text("Zoom.Help"), this);
	help->setWordWrap(true);
	help->setAlignment(Qt::AlignTop);
	grid->addWidget(help, 0, 0);
	for (int i = 0; i < 3; i++) {
		grid->setColumnStretch(i, 1);
		grid->setRowStretch(i, 1);
	}

	connect(zoom_, &QComboBox::currentIndexChanged, this, [this]() { refresh(); });
	connect(brighten_, &QCheckBox::toggled, this, [this]() { setFrame(frame_, rect_); });
	connect(position, &QPushButton::clicked, this, [this]() { autoPosition(); });
}

void ZoomWindow::setFrame(FramePtr frame, const Rect &rect)
{
	if (!frame)
		return;
	frame_ = std::move(frame);
	image_ = QImage(frame_->bgra.data(), frame_->width, frame_->height, frame_->width * 4, QImage::Format_RGB32);
	adjusted_ = image_;
	if (brighten_->isChecked()) {
		static const auto table = []() {
			std::array<uint8_t, 256> t{};
			for (int i = 0; i < 256; i++)
				t[i] = uint8_t(std::lround(255.0 * std::pow(i / 255.0, 0.4)));
			return t;
		}();
		QImage bright(image_.size(), QImage::Format_RGB32);
		for (int y = 0; y < image_.height(); y++) {
			const uchar *src = image_.constScanLine(y);
			uchar *dst = bright.scanLine(y);
			for (int x = 0; x < image_.width() * 4; x++)
				dst[x] = table[src[x]];
		}
		adjusted_ = bright;
	}
	rect_ = rect;
	if (!positioned_)
		autoPosition();
	refresh();
}

void ZoomWindow::setRect(const Rect &rect)
{
	rect_ = rect;
	refresh();
}

void ZoomWindow::setUnsure(uint8_t sides)
{
	unsure_ = sides;
	refresh();
}

void ZoomWindow::autoPosition()
{
	if (image_.isNull())
		return;
	positioned_ = true;
	auto brightness = [&](int x, int y) {
		if (x < 0 || y < 0 || x >= image_.width() || y >= image_.height())
			return 0;
		const QRgb c = image_.pixel(x, y);
		return std::max(qRed(c), std::max(qGreen(c), qBlue(c)));
	};
	for (ZoomPane *pane : panes_) {
		const Side side = pane->side();
		const bool vertical = isVertical(side);
		const int from = vertical ? rect_.top : rect_.left, to = vertical ? rect_.bottom : rect_.right;
		const int edge = boundary(rect_, side);
		const int inward = side == SideLeft || side == SideTop ? 1 : -1;
		const int first = inward > 0 ? edge : edge - 1; // 残す側の一番端の線
		// 境目の内側が明るく、内と外の差が大きい所ほど見やすい
		constexpr int block = 24;
		double best = -1;
		int at = (from + to) / 2;
		for (int a = from; a + block <= to; a += block) {
			double score = 0;
			for (int k = a; k < a + block; k += 3) {
				for (int depth : {0, 1, 3, 6}) {
					const int in = first + inward * depth, out = first - inward * (depth + 1);
					const int inside = vertical ? brightness(in, k) : brightness(k, in);
					const int outside = vertical ? brightness(out, k) : brightness(k, out);
					score += std::abs(inside - outside) + inside * 0.25;
				}
			}
			// 同じくらいなら中央寄りを選ぶ
			const double center = std::abs(a + block / 2.0 - (from + to) / 2.0) / std::max(1, to - from);
			score *= 1.0 - center * 0.3;
			if (score > best) {
				best = score;
				at = a + block / 2;
			}
		}
		pane->setAlong(at);
	}
	refresh();
}

void ZoomWindow::refresh()
{
	if (!overview_)
		return;
	const int values[] = {rect_.top, rect_.left, image_.width() - rect_.right, image_.height() - rect_.bottom};
	for (size_t i = 0; i < panes_.size(); i++) {
		ZoomPane *pane = panes_[i];
		if (!pane)
			continue;
		if (auto *label = findChild<QLabel *>(QStringLiteral("value%1").arg(int(pane->side())))) {
			QString value = QStringLiteral("%1  %2").arg(text(sideKey(pane->side()))).arg(values[i]);
			if (unsure_ & pane->side())
				value += QStringLiteral("  ⚠ ") + text("Zoom.Unsure");
			label->setText(value);
		}
		pane->update();
	}
	overview_->update();
}

void ZoomWindow::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
	positioned_ = false;
	if (onVisibleChanged)
		onVisibleChanged();
}

void ZoomWindow::hideEvent(QHideEvent *event)
{
	QWidget::hideEvent(event);
	if (onVisibleChanged)
		onVisibleChanged();
}
