#ifndef VOLUMEMETER_H
#define VOLUMEMETER_H

#include <QProgressBar>
#include <QWheelEvent>
#include <QColor>

class volume_meter : public QProgressBar
{
    Q_OBJECT
    Q_PROPERTY(QColor barColor READ getBarColor WRITE setBarColor)
    Q_PROPERTY(QColor trackColor READ getTrackColor WRITE setTrackColor)

   public:
    explicit volume_meter(QWidget* parent = nullptr);

    [[nodiscard]] QColor getBarColor() const { return bar_color_; }
    void setBarColor(const QColor& color)
    {
        bar_color_ = color;
        update();
    }
    [[nodiscard]] QColor getTrackColor() const { return track_color_; }
    void setTrackColor(const QColor& color)
    {
        track_color_ = color;
        update();
    }

    [[nodiscard]] bool is_dragging() const { return dragging_; }

   signals:
    // 拖动结束时会以最终值再发送一次。
    void value_changed(int value);

   protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool event(QEvent* event) override;

   private:
    void setValueFromPosition(const QPoint& pos);
    bool dragging_ = false;
    QColor bar_color_;
    QColor track_color_{"#D4DEEA"};
};

#endif
