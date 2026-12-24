#ifndef APP_FRAME_H
#define APP_FRAME_H

#include <QColor>
#include <QVariantAnimation>
#include <QWidget>

class QImage;
class QPainter;

// 窗口最外层的边框和背景，上半部分带一点当前封面的颜色。
class app_frame final : public QWidget
{
    Q_OBJECT
    Q_PROPERTY(QColor baseColor READ base_color WRITE set_base_color)
    Q_PROPERTY(QColor borderColor READ border_color WRITE set_border_color)
    Q_PROPERTY(int borderWidth READ border_width WRITE set_border_width)
    Q_PROPERTY(bool coverTint READ cover_tint WRITE set_cover_tint)

   public:
    explicit app_frame(QWidget* parent = nullptr);

    [[nodiscard]] QColor base_color() const { return base_color_; }
    void set_base_color(const QColor& color);
    [[nodiscard]] QColor border_color() const { return border_color_; }
    void set_border_color(const QColor& color);
    [[nodiscard]] int border_width() const { return border_width_; }
    // 内容区随边框宽度内缩。
    void set_border_width(int width);
    // 关闭后背景始终为纯色，不随封面变化。
    [[nodiscard]] bool cover_tint() const { return cover_tint_; }
    void set_cover_tint(bool enabled);

    // 没有封面时传入空图片，背景恢复为纯色。
    void set_cover(const QImage& cover);
    // 只取封面颜色的色相和饱和度，亮度固定，保证任何封面上文字都看得清。
    [[nodiscard]] static QColor tinted(const QColor& base, const QColor& cover_color);
    void paint_background(QPainter& painter) const;

   protected:
    void paintEvent(QPaintEvent* event) override;

   private:
    [[nodiscard]] QColor target_color() const;
    // 切换主题时其他控件立即变色，背景不做过渡。
    void reset_color();

    QColor base_color_{Qt::white};
    QColor border_color_{Qt::lightGray};
    int border_width_ = 1;
    bool cover_tint_ = true;
    // 当前封面的代表色，没有封面时无效。
    QColor cover_color_;
    QColor top_color_{Qt::white};
    QVariantAnimation fade_;
};

// 盖在其他控件上的面板，背景与窗口在同一位置的背景一致，看不出边界。
class app_frame_panel final : public QWidget
{
   public:
    app_frame_panel(const app_frame* frame, QWidget* parent) : QWidget(parent), frame_(frame) {}

   protected:
    void paintEvent(QPaintEvent* event) override;

   private:
    const app_frame* frame_;
};

#endif
