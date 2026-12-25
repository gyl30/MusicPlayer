#include <cmath>
#include <QPainter>
#include <QTextOption>
#include <QFontMetrics>
#include <QShowEvent>
#include <QHideEvent>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QStyle>
#include <QStyleOption>
#include "lyrics_widget.h"

constexpr qint64 kLyricPredictionOffsetMs = 250;

constexpr double kScrollSmoothingFactor = 0.1;

constexpr int kAnimationFrameInterval = 16;

constexpr int kManualScrollHoldMs = 3000;

constexpr int kLineHorizontalPadding = 20;

constexpr int kRoundedRowInset = 10;

lyrics_widget::lyrics_widget(QWidget* parent) : QWidget(parent)
{
    update_fonts();

    color_normal_ = QColor("#5B616B");
    color_active_ = QColor("#1478E8");

    animation_timer_ = new QTimer(this);
    animation_timer_->setInterval(kAnimationFrameInterval);
    connect(animation_timer_, &QTimer::timeout, this, &lyrics_widget::on_animation_timer);

    manual_scroll_hold_ = new QTimer(this);
    manual_scroll_hold_->setSingleShot(true);
    manual_scroll_hold_->setInterval(kManualScrollHoldMs);
    connect(manual_scroll_hold_, &QTimer::timeout, this, [this]
    {
        if (isVisible() && !lyrics_.isEmpty()) animation_timer_->start();
    });
    setMouseTracking(true);

    setAttribute(Qt::WA_OpaquePaintEvent, false);
}

lyrics_widget::~lyrics_widget() = default;

void lyrics_widget::set_lyrics(const QList<LyricLine>& lyrics)
{
    lyrics_ = lyrics;
    manual_scroll_hold_->stop();
    current_index_ = -1;
    target_scroll_y_ = 0;

    current_scroll_y_ = height() / 2.0;

    layout_dirty_ = true;
    setAccessibleDescription({});
    if (lyrics_.isEmpty()) animation_timer_->stop();
    else if (isVisible()) animation_timer_->start();
    update();
}

void lyrics_widget::clear()
{
    set_lyrics({});
}

void lyrics_widget::set_current_time(qint64 time_ms)
{

    if (lyrics_.isEmpty())
    {
        return;
    }

    int new_index = get_line_at_time(time_ms + kLyricPredictionOffsetMs);
    if (new_index != current_index_)
    {
        current_index_ = new_index;
        setAccessibleDescription(current_index_ >= 0 ? lyrics_[current_index_].text : QString());
        if (isVisible()) animation_timer_->start();
        update();
    }
}

int lyrics_widget::get_line_at_time(qint64 time_ms) const
{
    if (lyrics_.isEmpty())
    {
        return -1;
    }

    for (int i = 0; i < lyrics_.size(); ++i)
    {
        if (time_ms >= lyrics_[i].timestamp_ms)
        {
            if (i == lyrics_.size() - 1 || time_ms < lyrics_[i + 1].timestamp_ms)
            {
                return i;
            }
        }
    }
    return -1;
}

void lyrics_widget::update_fonts()
{
    const bool reading = height() > 180;
    font_normal_ = font();
    font_normal_.setPointSize(reading ? 12 : 10);
    font_active_ = font();
    font_active_.setPointSize(reading ? 15 : 12);
    font_active_.setBold(true);
    line_spacing_ = reading ? 16 : 8;
    layout_dirty_ = true;
}

// 切换主题会更换字体。
void lyrics_widget::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() != QEvent::FontChange) return;
    update_fonts();
    if (isVisible() && !lyrics_.isEmpty()) animation_timer_->start();
    update();
}

void lyrics_widget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    update_fonts();
    // 当前行以垂直中心为准，高度变化时先随中心平移，避免歌词短暂移出可见区域。
    if (event->oldSize().isValid()) current_scroll_y_ += (height() - event->oldSize().height()) / 2.0;
    if (isVisible() && !lyrics_.isEmpty()) animation_timer_->start();
}

void lyrics_widget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (!lyrics_.isEmpty()) animation_timer_->start();
}

void lyrics_widget::hideEvent(QHideEvent* event)
{
    animation_timer_->stop();
    QWidget::hideEvent(event);
}

void lyrics_widget::wheelEvent(QWheelEvent* event)
{
    if (line_rects_.isEmpty()) return;
    animation_timer_->stop();
    manual_scroll_hold_->start();
    current_scroll_y_ = qBound(height() / 2.0 - line_rects_.last().bottom(),
                              current_scroll_y_ + event->angleDelta().y() / 2.0, height() / 2.0);
    target_scroll_y_ = current_scroll_y_;
    update();
    event->accept();
}

int lyrics_widget::line_at(const QPointF& position) const
{
    if (layout_dirty_)
    {
        return -1;
    }
    const QPointF content = position - QPointF(kLineHorizontalPadding, current_scroll_y_);
    for (int i = 0; i < line_rects_.size(); ++i)
    {
        // 行间空隙归相邻的行，与整行底色的范围一致。
        if (line_rects_[i].adjusted(0, -line_spacing_ / 2.0, 0, line_spacing_ / 2.0).contains(content))
        {
            return i;
        }
    }
    return -1;
}

void lyrics_widget::mouseMoveEvent(QMouseEvent* event)
{
    setCursor(line_at(event->position()) >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
    QWidget::mouseMoveEvent(event);
}

void lyrics_widget::leaveEvent(QEvent* event)
{
    update();
    QWidget::leaveEvent(event);
}

void lyrics_widget::mouseReleaseEvent(QMouseEvent* event)
{
    const int line = event->button() == Qt::LeftButton ? line_at(event->position()) : -1;
    if (line < 0)
    {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    manual_scroll_hold_->stop();
    emit line_clicked(lyrics_[line].timestamp_ms);
    event->accept();
}

void lyrics_widget::update_layout()
{
    if (width() <= 0)
    {
        return;
    }

    line_rects_.clear();
    line_rects_.reserve(lyrics_.size());

    QFontMetrics fm(font_active_);
    int max_width = width() - (kLineHorizontalPadding * 2);

    double current_y = vertical_padding_;

    for (const auto& line : lyrics_)
    {
        QRect rect = fm.boundingRect(0, 0, max_width, 0, Qt::TextWordWrap | Qt::AlignCenter, line.text);

        line_rects_.append(QRectF(0, current_y, max_width, rect.height()));
        current_y += rect.height() + line_spacing_;
    }

    layout_dirty_ = false;
}

void lyrics_widget::on_animation_timer()
{
    if (layout_dirty_) update_layout();
    if (manual_scroll_hold_->isActive())
    {
        animation_timer_->stop();
        return;
    }
    if (lyrics_.isEmpty() || line_rects_.isEmpty())
    {
        animation_timer_->stop();
        return;
    }

    if (current_index_ >= 0 && current_index_ < line_rects_.size())
    {
        QRectF target_line = line_rects_[current_index_];
        double line_center_y = target_line.y() + (target_line.height() / 2.0);

        target_scroll_y_ = (height() / 2.0) - line_center_y;
    }
    else
    {
        target_scroll_y_ = height() / 2.0;
    }

    if (std::abs(target_scroll_y_ - current_scroll_y_) > 0.5)
    {
        current_scroll_y_ += (target_scroll_y_ - current_scroll_y_) * kScrollSmoothingFactor;
        update();
    }
    else animation_timer_->stop();
}

void lyrics_widget::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    QStyleOption option;
    option.initFrom(this);
    style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, this);
    painter.setRenderHint(QPainter::Antialiasing);
    // 滚动的歌词不压住样式表画的边框。
    painter.setClipRect(rect().adjusted(1, 1, -1, -1));

    if (lyrics_.isEmpty())
    {
        painter.setFont(font_normal_);
        painter.setPen(color_normal_);
        painter.drawText(rect(), Qt::AlignCenter, "没有歌词");
        return;
    }

    if (layout_dirty_)
    {
        update_layout();
    }

    // 歌词会自己滚动，每次绘制时按鼠标的实际位置确定所在行。
    const int hovered = underMouse() ? line_at(mapFromGlobal(QCursor::pos())) : -1;
    const int inset = row_radius_ > 0 ? kRoundedRowInset : 0;
    painter.translate(kLineHorizontalPadding, current_scroll_y_);

    for (int i = 0; i < lyrics_.size(); ++i)
    {
        const QRectF& line_rect = line_rects_[i];

        double screen_y = line_rect.y() + current_scroll_y_;
        if (screen_y > height() || screen_y + line_rect.height() < 0)
        {
            continue;
        }

        bool is_active = (i == current_index_);

        if (is_active || i == hovered)
        {
            const double margin = line_spacing_ / 2.0;
            const QRectF row(inset - kLineHorizontalPadding, line_rect.y() - margin, width() - 2 * inset, line_rect.height() + line_spacing_);
            painter.setPen(Qt::NoPen);
            painter.setBrush(is_active ? active_background_ : hover_background_);
            painter.drawRoundedRect(row, row_radius_, row_radius_);
        }

        if (is_active)
        {
            painter.setFont(font_active_);
            painter.setPen(color_active_);
        }
        else
        {
            painter.setFont(font_normal_);

            painter.setPen(color_normal_);
        }

        painter.drawText(line_rect, Qt::TextWordWrap | Qt::AlignCenter, lyrics_[i].text);
    }
}
