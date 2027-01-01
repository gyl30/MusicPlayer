#ifndef PLAYBACK_CONTROLLER_H
#define PLAYBACK_CONTROLLER_H

#include <QObject>
#include <atomic>
#include <memory>
#include <optional>
#include <utility>
#include <QMap>
#include <QByteArray>
#include <QList>
#include "audio_packet.h"
#include "player_window.h"

class QThread;
class audio_decoder;
class audio_player;
struct audio_packet;

class playback_controller : public QObject
{
    Q_OBJECT

   public:
    explicit playback_controller(QObject* parent = nullptr);
    ~playback_controller() override;

    void prepare_next(const QString& path);
    void confirm_next(const QString& path, float normalization);
    bool is_media_loaded() const { return is_media_loaded_; }
    std::optional<qint64> seek_target_ms() const { return seek_target_ms_; }

   public slots:
    void play_file(const QString& file_path, qint64 start_position_ms = 0);
    // 在后台读取歌曲的标签、封面和歌词，不播放；播放其他歌曲或停止后结果作废。
    void load_track_info(const QString& file_path);
    void seek(qint64 position_ms);
    void stop();
    void set_background(bool value);
    void pause_resume();
    void set_volume(int volume_percent);
    void set_normalization_gain(float factor);

   signals:
    void track_info_ready(qint64 duration_ms);
    void progress_updated(qint64 current_ms, qint64 total_ms);
    void approaching_end();
    void playback_finished();
    // detail 是底层库给出的英文说明，可能为空。
    void playback_error(const QString& error_message, const QString& detail);
    void file_unavailable(const QString& file_path);
    void seek_finished(bool success);
    void playback_started(const QString& file_path, const QString& file_name);
    void seek_completed(qint64 actual_ms);
    void metadata_ready(const QMap<QString, QString>& metadata);
    void cover_art_ready(const QByteArray& image_data);
    void lyrics_updated(const QList<LyricLine>& lyrics);
    void playback_paused(bool is_paused);

   private slots:
    void on_duration_ready(qint64 session_id, qint64 duration_ms, const pcm_format& format);
    void on_decoder_seek_finished(qint64 session_id, qint64 actual_seek_ms);
    void on_player_ready(qint64 session_id);
    void on_player_seek_handled(qint64 session_id);
    void on_progress_update(qint64 session_id, qint64 current_ms);
    void on_playback_completed(qint64 session_id);
    void on_buffer_level_low(qint64 session_id);
    void on_decoding_error(qint64 session_id, const QString& error_message, const QString& detail);
    void on_metadata_ready(qint64 session_id, const QMap<QString, QString>& metadata);
    void on_cover_art_ready(qint64 session_id, const QByteArray& image_data);
    void on_lyrics_ready(qint64 session_id, const QList<LyricLine>& lyrics);

   private:
    struct prepared_track;
    audio_decoder* create_decoder();
    void connect_stream();
    void activate_prepared();
    void cancel_preparation();
    void reset_session();
    void create_player();
    void cleanup_player();
    void resume_decoding(qint64 session_id);
    void dispatch_seek();
    // source 是出错的组件名，只用于日志。
    void fail_session(const char* source, qint64 session_id, const QString& error_message, const QString& detail);
    void report_pending_error();

    audio_decoder* decoder_ = nullptr;
    audio_decoder* standby_ = nullptr;
    std::unique_ptr<prepared_track> next_;
    QThread* player_thread_ = nullptr;
    audio_player* player_ = nullptr;

    bool is_playing_ = false;
    pcm_format output_format_;
    bool is_media_loaded_ = false;
    qint64 total_duration_ms_ = 0;
    qint64 last_position_ms_ = 0;
    std::atomic<qint64> session_id_counter_{0};
    qint64 current_session_id_ = 0;
    bool background_ = false;
    bool is_paused_ = false;
    bool in_handoff_window_ = false;
    std::optional<qint64> seek_target_ms_;
    qint64 dispatched_seek_ms_ = 0;
    qint64 playback_start_position_ms_ = 0;
    // 解码中途的错误（说明和细节），等缓冲的声音播完后再报告。
    std::optional<std::pair<QString, QString>> pending_error_;
    int cached_volume_ = 80;
    float normalization_gain_ = 1;
};

#endif
