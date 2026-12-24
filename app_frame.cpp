#include <QImage>
#include <QLayout>
#include <QLinearGradient>
#include <QPainter>
#include <QStyleOption>

#include "app_frame.h"

namespace
{
constexpr int kFadeMs = 300;
// 封面颜色从顶部开始，到窗口高度的这个比例处完全消失。
constexpr double kTintHeight = 0.55;

QColor mixed(const QColor& from, const QColor& to, float ratio)
{
    const auto channel = [ratio](float a, float b) { return a + (b - a) * ratio; };
    return QColor::fromRgbF(channel(from.redF(), to.redF()), channel(from.greenF(), to.greenF()), channel(from.blueF(), to.blueF()));
}

// 按鲜艳程度加权平均，避免大片黑白背景冲淡封面的主色。
QColor representative_color(const QImage& cover)
{
    constexpr int kSamples = 24;
    const QImage sampled = cover.scaled(kSamples, kSamples, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    float red = 0;
    float green = 0;
    float blue = 0;
    float total = 0;
    for (int y = 0; y < sampled.height(); ++y)
    {
        for (int x = 0; x < sampled.width(); ++x)
        {
            const QColor color = sampled.pixelColor(x, y);
            const float weight = 0.05F + color.hsvSaturationF() * color.valueF();
            red += color.redF() * weight;
            green += color.greenF() * weight;
            blue += color.blueF() * weight;
            total += weight;
        }
    }
    return total > 0 ? QColor::fromRgbF(red / total, green / total, blue / total) : QColor();
}
}  // namespace

app_frame::app_frame(QWidget* parent) : QWidget(parent)
{
    fade_.setDuration(kFadeMs);
    connect(&fade_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value)
    {
        top_color_ = value.value<QColor>();
        update();
    });
}

void app_frame::set_base_color(const QColor& color)
{
    if (base_color_ == color) return;
    base_color_ = color;
    reset_color();
}

void app_frame::set_cover_tint(bool enabled)
{
    if (cover_tint_ == enabled) return;
    cover_tint_ = enabled;
    reset_color();
}

void app_frame::reset_color()
{
    fade_.stop();
    top_color_ = target_color();
    update();
}

void app_frame::set_border_width(int width)
{
    border_width_ = width;
    if (layout() != nullptr) layout()->setContentsMargins(width, width, width, width);
    update();
}

void app_frame::set_border_color(const QColor& color)
{
    border_color_ = color;
    update();
}

void app_frame::set_cover(const QImage& cover)
{
    const QColor color = cover.isNull() ? QColor() : representative_color(cover);
    if (color == cover_color_) return;
    cover_color_ = color;
    fade_.stop();
    fade_.setStartValue(top_color_);
    fade_.setEndValue(target_color());
    fade_.start();
}

QColor app_frame::target_color() const { return cover_tint_ && cover_color_.isValid() ? tinted(base_color_, cover_color_) : base_color_; }

QColor app_frame::tinted(const QColor& base, const QColor& cover_color)
{
    const bool dark = base.lightnessF() < 0.5F;
    const QColor tint = QColor::fromHslF(qMax(0.0F, cover_color.hslHueF()), qMin(0.7F, cover_color.hslSaturationF()), dark ? 0.42F : 0.6F);
    return mixed(base, tint, dark ? 0.26F : 0.17F);
}

void app_frame::paint_background(QPainter& painter) const
{
    QLinearGradient gradient(0, 0, 0, height() * kTintHeight);
    gradient.setColorAt(0, top_color_);
    gradient.setColorAt(1, base_color_);
    painter.fillRect(rect(), gradient);
}

void app_frame::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    paint_background(painter);
    painter.setPen(border_color_);
    for (int i = 0; i < border_width_; ++i) painter.drawRect(rect().adjusted(i, i, -1 - i, -1 - i));
}

void app_frame_panel::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    const QPoint offset = mapTo(frame_, QPoint());
    painter.translate(-offset);
    frame_->paint_background(painter);
    painter.translate(offset);
    QStyleOption option;
    option.initFrom(this);
    style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, this);
}
