#ifndef PLAYER_WINDOW_H
#define PLAYER_WINDOW_H

#include <QWidget>
#include <QImage>
#include <QMap>
#include <QByteArray>
#include <QPixmap>
#include <QList>
#include "audio_packet.h"

class QSlider;
class QLabel;
class QPushButton;
class QEvent;
class QGridLayout;
class QHBoxLayout;
class QVBoxLayout;
class volume_meter;
class scrolling_text_label;
class playback_controller;
class playlist_window;

enum class playback_mode : uint8_t
{
    ListLoop,
    SingleLoop,
    Shuffle,
    Sequential
};

class player_window : public QWidget
{
    Q_OBJECT

   public:
    explicit player_window(playback_controller* controller, playlist_window* main_wnd);
    ~player_window() override;
    void set_playback_mode(playback_mode mode);
    void restore_idle_state(const QString& file_path, qint64 position_ms, qint64 duration_ms = 0);

   signals:
    // 没有歌曲或还在读取封面时图片为空。
    void cover_changed(const QImage& cover);
    void next_requested();
    void previous_requested();
    void playback_mode_changed(playback_mode new_mode);
    void stop_requested();
    void play_requested();

   public slots:
    void update_track_info(qint64 duration_ms);
    void on_playback_started(const QString& file_path, const QString& file_name);
    void update_progress(qint64 current_ms, qint64 total_ms);
    void handle_playback_error(const QString& error_message, const QString& detail);
    void on_metadata_updated(const QMap<QString, QString>& metadata);
    void on_cover_art_updated(const QByteArray& image_data);
    void on_playback_stopped();
    void on_playback_finished();
    void on_playback_paused(bool is_paused);

   protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

   private slots:
    void on_seek_requested();
    void on_play_pause_clicked();
    void on_next_clicked();
    void on_prev_clicked();
    void on_stop_clicked();
    void on_volume_changed(int value);
    void on_mute_clicked();
    void on_playback_mode_clicked();

   private:
    void setup_ui();
    // 按是否紧凑摆放时间、进度条和播放控制。
    void arrange(bool compact);
    void setup_connections();
    void update_playback_mode_button_style();
    void reset_ui();
    void set_time_text(const QString& text);
    void set_track_title(const QString& title);
    // 歌手一行也用来显示播放错误，error 为真时使用醒目的颜色。
    void set_artist_text(const QString& text, const QString& tool_tip = {}, bool error = false);
    void update_volume_button();
    void clear_cover_art();
    void refresh_cover_art();
    void update_label_heights();

   private:
    playback_controller* controller_ = nullptr;


    QSlider* progress_slider_ = nullptr;
    volume_meter* volume_meter_ = nullptr;

    QPushButton* prev_button_ = nullptr;
    QPushButton* play_pause_button_ = nullptr;
    QPushButton* next_button_ = nullptr;
    QPushButton* stop_button_ = nullptr;
    QPushButton* shuffle_button_ = nullptr;

    QLabel* time_label_ = nullptr;
    QLabel* duration_label_ = nullptr;
    QLabel* artist_label_ = nullptr;
    QLabel* album_label_ = nullptr;
    QVBoxLayout* root_layout_ = nullptr;
    QVBoxLayout* details_layout_ = nullptr;
    QGridLayout* progress_layout_ = nullptr;
    QWidget* controls_ = nullptr;
    QHBoxLayout* controls_layout_ = nullptr;
    QPushButton* volume_button_ = nullptr;
    // 最近一次非零音量，取消静音时恢复。
    int unmuted_volume_ = 80;
    // 当前歌曲的路径，决定默认封面的样式。
    QString cover_file_path_;
    QPixmap cover_pixmap_;
    QLabel* cover_art_label_ = nullptr;
    scrolling_text_label* track_title_label_ = nullptr;

    bool is_paused_ = false;
    bool is_slider_pressed_ = false;

    playback_mode current_mode_ = playback_mode::ListLoop;
};

#endif
