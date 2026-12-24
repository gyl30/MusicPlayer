#include <QColor>
#include <QCryptographicHash>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRandomGenerator>
#include <QtMath>
#include <array>

#include "default_cover.h"

namespace
{
constexpr int kSide = 480;

struct palette
{
    const char* from;
    const char* to;
    const char* accent;
};

constexpr std::array<palette, 8> kPalettes{{
    {"#4B3F9E", "#C65B9B", "#FFD3A8"},
    {"#125E75", "#36B39A", "#E9F7C8"},
    {"#C2483D", "#F2A65A", "#FFF0D2"},
    {"#1F3C88", "#4FA3D9", "#DDF3FF"},
    {"#2F6B46", "#A3BE5C", "#FBF3C4"},
    {"#7A2E5D", "#E0637A", "#FFDCD6"},
    {"#33415C", "#8296B3", "#F4E3C1"},
    {"#8A5A2B", "#DDB05F", "#FFF5DC"},
}};

QColor with_alpha(QColor color, double alpha)
{
    color.setAlphaF(static_cast<float>(alpha));
    return color;
}

// 右下角露出大半张唱片。
void draw_record(QPainter& painter, const QColor& accent, QRandomGenerator& random)
{
    const QPointF center(kSide * (0.52 + random.bounded(0.16)), kSide * (0.52 + random.bounded(0.16)));
    const double radius = kSide * 0.4;
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(20, 20, 28, 215));
    painter.drawEllipse(center, radius, radius);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 34), 2));
    for (double ring = 0.48; ring < 0.96; ring += 0.09) painter.drawEllipse(center, radius * ring, radius * ring);
    painter.setPen(Qt::NoPen);
    painter.setBrush(accent);
    painter.drawEllipse(center, radius * 0.34, radius * 0.34);
    painter.setBrush(QColor(20, 20, 28));
    painter.drawEllipse(center, radius * 0.05, radius * 0.05);
}

// 自上而下层层叠起的声波。
void draw_waves(QPainter& painter, const QColor& accent, QRandomGenerator& random)
{
    constexpr int kLayers = 4;
    painter.setPen(Qt::NoPen);
    for (int layer = 0; layer < kLayers; ++layer)
    {
        const double base = kSide * (0.4 + layer * 0.15);
        const double height = kSide * (0.05 + random.bounded(0.06));
        const double phase = random.bounded(2 * M_PI);
        const double cycles = 0.8 + random.bounded(0.8);
        QPainterPath wave(QPointF(0, kSide));
        for (int x = 0; x <= kSide; x += 4) wave.lineTo(x, base + height * qSin(phase + cycles * 2 * M_PI * x / kSide));
        wave.lineTo(kSide, kSide);
        painter.setBrush(with_alpha(accent, 0.16 + layer * 0.12));
        painter.drawPath(wave);
    }
}

// 上下对称的均衡器竖条。
void draw_bars(QPainter& painter, const QColor& accent, QRandomGenerator& random)
{
    constexpr int kBars = 9;
    constexpr double kStep = kSide * 0.8 / kBars;
    constexpr double kWidth = kStep * 0.56;
    painter.setPen(Qt::NoPen);
    painter.setBrush(with_alpha(accent, 0.88));
    for (int bar = 0; bar < kBars; ++bar)
    {
        const double height = kSide * (0.14 + random.bounded(0.46));
        const double left = kSide * 0.1 + bar * kStep + (kStep - kWidth) / 2;
        painter.drawRoundedRect(QRectF(left, (kSide - height) / 2, kWidth, height), kWidth / 2, kWidth / 2);
    }
}

// 从一角扩散开的光环。
void draw_rings(QPainter& painter, const QColor& accent, QRandomGenerator& random)
{
    const QPointF center(random.bounded(2) * kSide, random.bounded(2) * kSide);
    painter.setPen(Qt::NoPen);
    painter.setBrush(with_alpha(accent, 0.15));
    for (int ring = 5; ring > 0; --ring)
    {
        const double radius = kSide * (0.21 * ring + random.bounded(0.05));
        painter.drawEllipse(center, radius, radius);
    }
}

constexpr std::array kPatterns{draw_record, draw_waves, draw_bars, draw_rings};
}  // namespace

QImage default_cover(const QString& file_path)
{
    // qHash 的结果不保证各版本相同，改用固定的摘要作随机种子。
    const QByteArray digest = QCryptographicHash::hash(file_path.toUtf8(), QCryptographicHash::Md5);
    const auto byte = [&digest](int index) { return static_cast<quint8>(digest.at(index)); };
    QRandomGenerator random(byte(0) | byte(1) << 8 | byte(2) << 16);
    const palette& colors = kPalettes.at(byte(3) % kPalettes.size());

    QImage image(kSide, kSide, QImage::Format_RGB32);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    QLinearGradient background(0, 0, kSide, kSide);
    background.setColorAt(0, QColor(colors.from));
    background.setColorAt(1, QColor(colors.to));
    painter.fillRect(image.rect(), background);
    kPatterns.at(byte(4) % kPatterns.size())(painter, QColor(colors.accent), random);
    return image;
}
