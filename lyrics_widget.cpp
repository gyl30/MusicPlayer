#include <algorithm>
#include <limits>
#include "lyrics_parser.h"
#include <QPainter>
#include <QPaintEvent>
#include <QTextOption>
#include <QtConcurrent/QtConcurrentMap>
#include <QFontMetrics>
#include <QShowEvent>
#include <QHideEvent>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QStyle>
#include <QStyleOption>
#include "lyrics_widget.h"

constexpr qint64 kLyricPredictionOffsetMs = 250;

constexpr int kScrollDurationMs = 380;

constexpr int kAnimationFrameInterval = 16;

constexpr int kManualScrollHoldMs = 3000;

constexpr int kLineHorizontalPadding = 20;

constexpr int kReadingHeight = 180;

constexpr int kRoundedRowInset = 10;

lyrics_widget::lyrics_widget(QWidget* parent) : QWidget(parent)
{
    update_fonts();
    layout_pool_.setMaxThreadCount(qBound(1, QThread::idealThreadCount() / 2, 6));
    layout_pool_.setExpiryTimeout(2000);

    color_normal_ = QColor("#5B616B");
    color_active_ = QColor("#1478E8");

    animation_timer_ = new QTimer(this);
    animation_timer_->setInterval(kAnimationFrameInterval);
    connect(animation_timer_, &QTimer::timeout, this, &lyrics_widget::on_animation_timer);

    manual_scroll_hold_ = new QTimer(this);
    manual_scroll_hold_->setSingleShot(true);
    manual_scroll_hold_->setInterval(kManualScrollHoldMs);
    connect(manual_scroll_hold_, &QTimer::timeout, this, &lyrics_widget::start_animation);
    setMouseTracking(true);

    setAttribute(Qt::WA_OpaquePaintEvent, false);
}

lyrics_widget::~lyrics_widget() = default;

void lyrics_widget::set_lyrics(const QList<LyricLine>& lyrics)
{
    lyrics_ = lyrics;
    row_heights_.clear();
    manual_scroll_hold_->stop();
    current_index_ = -1;
    next_index_ = 0;
    active_layout_.clearLayout();
    // 逐字歌词按实际时间换行，避免切掉句尾的字。
    lead_ms_ = std::any_of(lyrics.cbegin(), lyrics.cend(), [](const auto& line) { return !line.cues.isEmpty(); })
                   ? 0 : kLyricPredictionOffsetMs;
    highlights_.clear();
    sung_ = 0;
    scroll_clock_.invalidate();
    target_scroll_y_ = 0;

    current_scroll_y_ = height() / 2.0;

    layout_dirty_ = true;
    setAccessibleDescription({});
    if (lyrics_.isEmpty()) animation_timer_->stop();
    else start_animation();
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

    const auto position = qMin(time_ms, std::numeric_limits<qint64>::max() - lead_ms_) + lead_ms_;
    const int next_index = get_line_at_time(position) + 1;
    if (next_index != next_index_)
    {
        next_index_ = next_index;
        current_index_ = next_index - 1;
        active_layout_.clearLayout();
        highlights_.clear();
        if (current_index_ >= 0)
        {
            // 同时出现译文和逐字原文时，优先跟随有时间标记的那一行。
            const auto ms = lyrics_[current_index_].timestamp_ms;
            for (int i = current_index_; i >= 0 && lyrics_[i].timestamp_ms == ms; --i)
            {
                if (lyrics_[i].cues.isEmpty()) continue;
                current_index_ = i;
                break;
            }
            const auto end = next_index < lyrics_.size() ? lyrics_[next_index].timestamp_ms - lead_ms_
                                                         : std::numeric_limits<qint64>::max();
            highlights_ = lyrics_parser::highlights(lyrics_[current_index_], end);
        }
        setAccessibleDescription(current_index_ >= 0 ? lyrics_[current_index_].text : QString());
        start_animation();
        update();
    }
    const auto next = std::upper_bound(highlights_.cbegin(), highlights_.cend(), time_ms,
                                       [](qint64 ms, const LyricCue& cue) { return ms < cue.ms; });
    const auto sung = next == highlights_.cbegin() ? 0 : std::prev(next)->offset;
    if (sung != sung_)
    {
        sung_ = sung;
        if (!layout_dirty_ && current_index_ >= 0 && active_layout_.lineCount() > 0)
        {
            const auto& line = line_rects_.at(current_index_);
            const qreal h = qMax(line.height(), active_layout_.boundingRect().height()) + line_spacing_;
            const qreal y = line.center().y() + current_scroll_y_ - h / 2;
            update(QRectF(0, y, width(), h).toAlignedRect());
        }
        else
        {
            update();
        }
    }
}

int lyrics_widget::get_line_at_time(qint64 time_ms) const
{
    const auto next = std::upper_bound(lyrics_.cbegin(), lyrics_.cend(), time_ms,
                                      [](qint64 ms, const LyricLine& line) { return ms < line.timestamp_ms; });
    return static_cast<int>(next - lyrics_.cbegin()) - 1;
}

void lyrics_widget::update_fonts()
{
    const bool reading = height() > kReadingHeight;
    row_heights_.clear();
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
    if (event->type() == QEvent::LayoutDirectionChange)
    {
        layout_dirty_ = true;
        row_heights_.clear();
    }
    if (event->type() != QEvent::FontChange) return;
    update_fonts();
    start_animation();
    update();
}

void lyrics_widget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    const auto old = event->oldSize();
    if (!old.isValid() || (old.height() > kReadingHeight) != (height() > kReadingHeight)) update_fonts();
    if (old.width() != width()) layout_dirty_ = true;
    // 当前行以垂直中心为准，高度变化时先随中心平移，避免歌词短暂移出可见区域。
    scroll_clock_.invalidate();
    if (old.isValid()) current_scroll_y_ += (height() - old.height()) / 2.0;
    start_animation();
}

void lyrics_widget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    start_animation();
}

void lyrics_widget::hideEvent(QHideEvent* event)
{
    animation_timer_->stop();
    QWidget::hideEvent(event);
}

void lyrics_widget::wheelEvent(QWheelEvent* event)
{
    const double scroll = qMin(height() / 2.0, current_scroll_y_ + event->angleDelta().y() / 2.0);
    ensure_layout(scroll);
    if (line_rects_.isEmpty()) return;
    animation_timer_->stop();
    manual_scroll_hold_->start();
    current_scroll_y_ = qMax(height() / 2.0 - line_rects_.last().bottom(), scroll);
    scroll_clock_.invalidate();
    target_scroll_y_ = current_scroll_y_;
    update();
    event->accept();
}

static auto first_row_at(const QList<QRectF>& rows, double y)
{
    return std::lower_bound(rows.cbegin(), rows.cend(), y,
                            [](const QRectF& row, double top) { return row.bottom() < top; });
}

int lyrics_widget::line_at(const QPointF& position) const
{
    if (layout_dirty_)
    {
        return -1;
    }
    const QPointF content = position - QPointF(kLineHorizontalPadding, current_scroll_y_);
    const double margin = line_spacing_ / 2.0;
    const auto row = first_row_at(line_rects_, content.y() - margin);
    if (row == line_rects_.cend() || !row->adjusted(0, -margin, 0, margin).contains(content)) return -1;
    return static_cast<int>(row - line_rects_.cbegin());
}

void lyrics_widget::mouseMoveEvent(QMouseEvent* event)
{
    const int line = line_at(event->position());
    const auto shape = line >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor;
    if (cursor().shape() != shape) setCursor(shape);
    // 悬停底色与绘制时的 QCursor::pos() 使用相同的整数坐标。
    const int hovered = line_at(mapFromGlobal(event->globalPosition().toPoint()));
    if (hovered != hovered_line_)
    {
        hovered_line_ = hovered;
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void lyrics_widget::leaveEvent(QEvent* event)
{
    hovered_line_ = -1;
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

static bool has_stable_wrap(const QString& text)
{
    if (text.isEmpty() || text.front().isSpace() || text.back().isSpace()) return false;
    return std::none_of(text.cbegin(), text.cend(), [](QChar c) {
        return (c != ' ' && c.isSpace()) || c == QChar::SoftHyphen;
    });
}

// 行的位置依赖前面所有行的折行高度。只计算到可见区域底部和当前行，往下滚动时接着计算。
void lyrics_widget::ensure_layout(double scroll)
{
    if (layout_dirty_)
    {
        active_layout_.clearLayout();
        normal_lines_.clear();
        line_rects_.clear();
        layout_dirty_ = false;
    }

    if (line_rects_.size() == lyrics_.size()) return;

    const double bottom = height() - scroll + line_spacing_ / 2.0;
    double y = line_rects_.isEmpty() ? vertical_padding_ : line_rects_.last().bottom() + line_spacing_;
    if (line_rects_.size() > current_index_ && y > bottom) return;

    const int max_width = width() - kLineHorizontalPadding * 2;
    const auto measure = [max_width](const QFontMetrics& fm, const QString& text)
    {
        return fm.boundingRect(0, 0, max_width, 0, Qt::TextWordWrap | Qt::AlignCenter, text).size();
    };
    const int begin = static_cast<int>(line_rects_.size());
    const int end = current_index_ + 1;
    if (end - begin >= 128)
    {
        line_rects_.resize(end);
        row_heights_.resize(end);
        auto* heights = row_heights_.data();
        const auto* lines = lyrics_.constData();
        auto* rows = line_rects_.data();
        QList<int> chunks;
        for (int i = begin; i < end; i += 32) chunks.append(i);
        QtConcurrent::blockingMap(&layout_pool_, chunks, [=, font = font_active_](int start)
        {
            const QFontMetrics fm(font);
            for (int i = start; i < qMin(start + 32, end); ++i)
            {
                auto& height = heights[i];
                if (max_width >= height.min_width && max_width <= height.max_width) continue;
                const auto& text = lines[i].text;
                const auto size = measure(fm, text);
                // 斜体与回退字体的右侧伸出量可能不同。直体的居中包围框两端各留一像素取整。
                const bool reusable = font.style() == QFont::StyleNormal && has_stable_wrap(text);
                const int min_width = reusable ? size.width() + 2 : max_width;
                height = {min_width, max_width, size.height()};
            }
        });
        for (int i = begin; i < end; ++i)
        {
            rows[i] = QRectF(0, y, max_width, heights[i].height);
            y += rows[i].height() + line_spacing_;
        }
    }
    const QFontMetrics fm(font_active_);
    for (auto i = line_rects_.size(); i < lyrics_.size() && (i < end || y <= bottom); ++i)
    {
        const int h = measure(fm, lyrics_.at(i).text).height();
        line_rects_.append(QRectF(0, y, max_width, h));
        y += h + line_spacing_;
    }
}

void lyrics_widget::start_animation()
{
    // Qt 最小化时仍可能报告子控件可见，进度更新不能重新启动动画。
    if (isVisible() && !window()->isMinimized() && !lyrics_.isEmpty() && !manual_scroll_hold_->isActive())
        animation_timer_->start();
}

void lyrics_widget::on_animation_timer()
{
    ensure_layout(current_scroll_y_);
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

    const double target = height() / 2.0 - (current_index_ < 0 ? 0.0 : line_rects_[current_index_].center().y());
    if (!scroll_clock_.isValid() || target != target_scroll_y_)
    {
        scroll_from_ = current_scroll_y_;
        target_scroll_y_ = target;
        scroll_clock_.start();
    }
    const double t = qMin(1.0, static_cast<double>(scroll_clock_.elapsed()) / kScrollDurationMs);
    const double scale = devicePixelRatioF();
    const auto remaining = qRound64((scroll_from_ - target) * (1.0 - t * t * (3.0 - 2.0 * t)) * scale);
    if (remaining == 0) animation_timer_->stop();
    const double next = target + static_cast<double>(remaining) / scale;
    if (next == current_scroll_y_) return;
    current_scroll_y_ = next;
    update();
}

void lyrics_widget::draw_normal(QPainter& painter, const QRectF& rect, int index)
{
    const auto& text = lyrics_.at(index).text;
    if (!text.contains('\n') && !text.contains('\t'))
    {
        auto* layout = normal_lines_.object(index);
        if (!layout)
        {
            layout = new QTextLayout(text, font_normal_);
            layout->setCacheEnabled(true);
            QTextOption option(Qt::AlignHCenter);
            option.setWrapMode(QTextOption::WordWrap);
            option.setTextDirection(painter.layoutDirection());
            layout->setTextOption(option);
            layout->beginLayout();
            const qreal leading = QFontMetricsF(font_normal_).leading();
            qreal y = 0;
            for (;;)
            {
                auto row = layout->createLine();
                if (!row.isValid()) break;
                row.setLineWidth(rect.width());
                // 对齐 drawText 的行距和垂直居中，末行保留字形的分数高度。
                row.setPosition({0, y});
                y = qCeil(y + row.ascent() + row.descent() + leading);
            }
            layout->endLayout();
            normal_lines_.insert(index, layout);
        }
        if (layout->lineCount() > 0)
        {
            const auto row = layout->lineAt(layout->lineCount() - 1);
            if (layout->minimumWidth() <= rect.width())
            {
                const qreal h = row.y() + row.ascent() + row.descent();
                painter.save();
                painter.setClipRect(rect, Qt::IntersectClip);
                layout->draw(&painter, {rect.left(), rect.center().y() - h / 2});
                painter.restore();
                return;
            }
        }
    }
    painter.drawText(rect, Qt::TextWordWrap | Qt::AlignCenter, text);
}

void lyrics_widget::draw_active(QPainter& painter, const QRectF& rect)
{
    if (active_layout_.lineCount() == 0)
    {
        active_layout_.setCacheEnabled(true);
        active_layout_.setText(lyrics_[current_index_].text);
        active_layout_.setFont(font_active_);
        QTextOption option(Qt::AlignHCenter);
        option.setWrapMode(QTextOption::WordWrap);
        active_layout_.setTextOption(option);
        active_layout_.beginLayout();
        qreal y = 0;
        for (;;)
        {
            auto row = active_layout_.createLine();
            if (!row.isValid()) break;
            row.setLineWidth(rect.width());
            row.setPosition({0, y});
            y += row.height();
        }
        active_layout_.endLayout();
    }
    QTextCharFormat sung;
    sung.setForeground(color_active_);
    painter.setPen(color_normal_);
    active_layout_.draw(&painter, QPointF(rect.left(), rect.center().y() - active_layout_.boundingRect().height() / 2),
                {{0, static_cast<int>(sung_), sung}});
}

void lyrics_widget::paintEvent(QPaintEvent* event)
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

    const bool relayout = layout_dirty_;
    ensure_layout(current_scroll_y_);

    // 歌词会自己滚动，每次绘制时按鼠标的实际位置确定所在行。
    const int hovered = underMouse() ? line_at(mapFromGlobal(QCursor::pos())) : -1;
    if (event->rect() == rect()) hovered_line_ = hovered;
    const int inset = row_radius_ > 0 ? kRoundedRowInset : 0;
    painter.translate(kLineHorizontalPadding, current_scroll_y_);

    const double margin = line_spacing_ / 2.0;
    const QRect dirty = event->rect();
    const double top = qMax(0.0, dirty.top() - margin) - current_scroll_y_;
    const double bottom = qMin<qreal>(height(), dirty.bottom() + 1.0 + margin) - current_scroll_y_;
    const auto first = first_row_at(line_rects_, top);
    for (auto i = first - line_rects_.cbegin(); i < line_rects_.size(); ++i)
    {
        const QRectF& line_rect = line_rects_[i];
        if (line_rect.top() > bottom) break;

        bool is_active = (i == current_index_);

        if (is_active || i == hovered)
        {
            const QRectF row(inset - kLineHorizontalPadding, line_rect.y() - margin, width() - 2 * inset, line_rect.height() + line_spacing_);
            painter.setPen(Qt::NoPen);
            painter.setBrush(is_active ? active_background_ : hover_background_);
            painter.drawRoundedRect(row, row_radius_, row_radius_);
        }

        if (is_active)
        {
            draw_active(painter, line_rect);
            continue;
        }
        painter.setFont(font_normal_);
        painter.setPen(color_normal_);
        if (relayout) painter.drawText(line_rect, Qt::TextWordWrap | Qt::AlignCenter, lyrics_.at(i).text);
        else draw_normal(painter, line_rect, static_cast<int>(i));
    }
}
