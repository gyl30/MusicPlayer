#ifndef LYRICS_WIDGET_H
#define LYRICS_WIDGET_H

#include <QWidget>
#include <QTextLayout>
#include <QList>
#include <QTimer>
#include <QCache>
#include <QThreadPool>
#include <QElapsedTimer>
#include <QFont>
#include <QColor>
#include <QRectF>
#include "audio_packet.h"

class lyrics_widget : public QWidget
{
    Q_OBJECT
    Q_PROPERTY(QColor normalColor READ normal_color WRITE set_normal_color)
    Q_PROPERTY(QColor activeColor READ active_color WRITE set_active_color)
    Q_PROPERTY(QColor activeBackground READ active_background WRITE set_active_background)
    Q_PROPERTY(QColor hoverBackground READ hover_background WRITE set_hover_background)
    Q_PROPERTY(int rowRadius READ row_radius WRITE set_row_radius)

   public:
    explicit lyrics_widget(QWidget* parent = nullptr);
    ~lyrics_widget() override;

    void set_lyrics(const QList<LyricLine>& lyrics);
    void set_current_time(qint64 time_ms);
    void clear();
    [[nodiscard]] bool has_lyrics() const { return !lyrics_.isEmpty(); }
    [[nodiscard]] QColor normal_color() const { return color_normal_; }
    void set_normal_color(const QColor& color)
    {
        color_normal_ = color;
        update();
    }
    [[nodiscard]] QColor active_color() const { return color_active_; }
    void set_active_color(const QColor& color)
    {
        color_active_ = color;
        update();
    }
    // 当前行和鼠标所在行的底色。
    [[nodiscard]] QColor active_background() const { return active_background_; }
    void set_active_background(const QColor& color)
    {
        active_background_ = color;
        update();
    }
    [[nodiscard]] QColor hover_background() const { return hover_background_; }
    void set_hover_background(const QColor& color)
    {
        hover_background_ = color;
        update();
    }
    // 底色的圆角；为 0 时铺满整行。
    [[nodiscard]] int row_radius() const { return row_radius_; }
    void set_row_radius(int radius)
    {
        row_radius_ = radius;
        update();
    }

   signals:
    void line_clicked(qint64 timestamp_ms);

   protected:
    void changeEvent(QEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

   private slots:
    void on_animation_timer();

   private:
    void start_animation();
    void update_fonts();
    void ensure_layout(double scroll);
    void draw_normal(QPainter& painter, const QRectF& rect, int index);
    void draw_active(QPainter& painter, const QRectF& rect);
    [[nodiscard]] int get_line_at_time(qint64 time_ms) const;
    [[nodiscard]] int line_at(const QPointF& position) const;

   private:
    QList<LyricLine> lyrics_;
    QList<QRectF> line_rects_;
    struct row_measurement
    {
        int min_width = 0;
        int max_width = -1;
        int height = 0;
    };
    QList<row_measurement> row_heights_;
    QThreadPool layout_pool_;
    QCache<int, QTextLayout> normal_lines_{48};

    int hovered_line_ = -1;
    int current_index_ = -1;
    int next_index_ = 0;
    qint64 lead_ms_ = 0;
    QTextLayout active_layout_;
    QList<LyricCue> highlights_;
    qsizetype sung_ = 0;
    QElapsedTimer scroll_clock_;
    double scroll_from_ = 0;

    double current_scroll_y_ = 0.0;
    double target_scroll_y_ = 0.0;
    QTimer* animation_timer_ = nullptr;
    // 手动滚动后暂停自动跟随，计时结束再回到当前行。
    QTimer* manual_scroll_hold_ = nullptr;

    QFont font_normal_;
    QFont font_active_;
    QColor color_normal_;
    QColor color_active_;
    QColor active_background_{Qt::transparent};
    QColor hover_background_{Qt::transparent};
    int row_radius_ = 0;
    int line_spacing_ = 15;
    int vertical_padding_ = 50;

    bool layout_dirty_ = false;
};

#endif
