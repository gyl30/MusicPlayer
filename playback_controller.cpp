#include <QMetaObject>
#include <QThread>
#include <QFileInfo>
#include <QFile>
#include <QDateTime>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif
#include "log.h"
#include "audio_player.h"
#include "audio_decoder.h"
#include "playback_controller.h"

struct playback_controller::prepared_track
{
    qint64 session;
    QString path;
    qint64 size;
    QDateTime modified;
    QDateTime changed;
#ifdef Q_OS_UNIX
    struct stat identity{};
#endif
    qint64 duration_ms = 0;
    pcm_format format;
    QMap<QString, QString> metadata;
    QByteArray cover;
    QList<LyricLine> lyrics;
    std::shared_ptr<audio_packet> first;
    QList<QFileInfo> sidecars;

    prepared_track(qint64 id, const QFileInfo& file)
        : session(id), path(file.filePath()), size(file.size()), modified(file.lastModified()), changed(file.metadataChangeTime())
    {
#ifdef Q_OS_UNIX
        ::stat(QFile::encodeName(path).constData(), &identity);
#endif
    }

    bool matches(const QFileInfo& file) const
    {
        if (path != file.filePath() || !file.isFile() || !file.isReadable() || size != file.size() ||
            modified != file.lastModified() || changed != file.metadataChangeTime()) return false;
#ifdef Q_OS_UNIX
        struct stat current{};
        if (::stat(QFile::encodeName(path).constData(), &current) != 0 ||
            identity.st_dev != current.st_dev || identity.st_ino != current.st_ino) return false;
#ifdef Q_OS_LINUX
        if (identity.st_ctim.tv_nsec != current.st_ctim.tv_nsec) return false;
#endif
#endif
        for (const QFileInfo& previous : sidecars)
        {
            const QFileInfo current(previous.filePath());
            if (previous.lastModified() != current.lastModified() || previous.size() != current.size() ||
                previous.metadataChangeTime() != current.metadataChangeTime()) return false;
        }
        return true;
    }
};

playback_controller::playback_controller(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<pcm_format>();
    qRegisterMetaType<std::shared_ptr<audio_packet>>("std::shared_ptr<audio_packet>");
    qRegisterMetaType<QMap<QString, QString>>("QMap<QString, QString>");
    qRegisterMetaType<QByteArray>("QByteArray");
    qRegisterMetaType<QList<LyricLine>>("QList<LyricLine>");
    qRegisterMetaType<playback_mode>("playback_mode");

    decoder_ = create_decoder();
    LOG_DEBUG("播放控制器已初始化");
}

audio_decoder* playback_controller::create_decoder()
{
    auto* thread = new QThread(this);
    auto* decoder = new audio_decoder();
    decoder->moveToThread(thread);
    connect(decoder, &audio_decoder::duration_ready, this, &playback_controller::on_duration_ready, Qt::QueuedConnection);
    connect(decoder, &audio_decoder::seek_finished, this, &playback_controller::on_decoder_seek_finished, Qt::QueuedConnection);
    connect(decoder, &audio_decoder::decoding_error, this, &playback_controller::on_decoding_error, Qt::QueuedConnection);
    connect(decoder, &audio_decoder::metadata_ready, this, &playback_controller::on_metadata_ready, Qt::QueuedConnection);
    connect(decoder, &audio_decoder::cover_art_ready, this, &playback_controller::on_cover_art_ready, Qt::QueuedConnection);
    connect(decoder, &audio_decoder::lyrics_ready, this, &playback_controller::on_lyrics_ready, Qt::QueuedConnection);

    connect(decoder, &audio_decoder::first_packet_ready, this,
            [this](qint64 session, const std::shared_ptr<audio_packet>& first, const QList<QFileInfo>& sidecars)
            {
                if (!next_ || next_->session != session) return;
                next_->first = first;
                next_->sidecars = sidecars;
                if (in_handoff_window_) emit approaching_end();
            }, Qt::QueuedConnection);
    connect(thread, &QThread::finished, decoder, &QObject::deleteLater);
    thread->start();
    return decoder;
}

playback_controller::~playback_controller()
{
    stop();
    for (auto* decoder : {decoder_, standby_})
    {
        if (!decoder) continue;
        auto* thread = decoder->thread();
        thread->quit();
        thread->wait();
    }
    LOG_DEBUG("播放控制器已销毁");
}

void playback_controller::cancel_preparation()
{
    if (!next_) return;
    next_.reset();
    if (player_)
        QMetaObject::invokeMethod(player_, [player = player_, session = current_session_id_]
        {
            player->set_continuation(session, {}, {}, 1);
        }, Qt::QueuedConnection);
    QMetaObject::invokeMethod(standby_, "shutdown", Qt::QueuedConnection);
}

void playback_controller::prepare_next(const QString& path)
{
    const QFileInfo file(path);
    if (next_ && next_->matches(file)) return;
    cancel_preparation();
    if (path.isEmpty() || !is_media_loaded_ || seek_target_ms_ || !file.isFile() || !file.isReadable()) return;

    if (!standby_) standby_ = create_decoder();
    next_ = std::make_unique<prepared_track>(++session_id_counter_, file);
    QMetaObject::invokeMethod(standby_, "prepare_decoding", Qt::QueuedConnection,
                              Q_ARG(qint64, next_->session), Q_ARG(QString, path), Q_ARG(pcm_format, output_format_));
}

void playback_controller::confirm_next(const QString& path, float normalization)
{
    if (!next_ || !next_->first || !player_ || is_paused_ || seek_target_ms_ || pending_error_ ||
        !is_media_loaded_ || !next_->matches(QFileInfo(path))) return;

    QMetaObject::invokeMethod(player_, [player = player_, session = current_session_id_, format = next_->format,
                                        first = next_->first, normalization]
    {
        player->set_continuation(session, format, first, normalization);
    }, Qt::QueuedConnection);
}

void playback_controller::connect_stream()
{
    connect(decoder_, &audio_decoder::packet_ready, player_, &audio_player::enqueue_packet, Qt::BlockingQueuedConnection);
    // pause_decoding 只修改互斥保护的状态，必须在生产下一包前施加背压。
    connect(player_, &audio_player::buffer_level_high, decoder_, &audio_decoder::pause_decoding, Qt::DirectConnection);
}

void playback_controller::activate_prepared()
{
    const auto track = std::move(next_);
    disconnect(decoder_, &audio_decoder::packet_ready, player_, &audio_player::enqueue_packet);
    disconnect(player_, &audio_player::buffer_level_high, decoder_, &audio_decoder::pause_decoding);
    QMetaObject::invokeMethod(decoder_, "shutdown", Qt::QueuedConnection);
    std::swap(decoder_, standby_);
    connect_stream();

    current_session_id_ = track->session;
    output_format_ = track->format;
    total_duration_ms_ = track->duration_ms;
    last_position_ms_ = 0;
    LOG_INFO("接续预解码歌曲 session {} file {}", current_session_id_, track->path.toStdString());
    emit playback_started(track->path, QFileInfo(track->path).fileName());
    if (current_session_id_ != track->session) return;

    is_media_loaded_ = true;
    QMetaObject::invokeMethod(player_, [player = player_, session = track->session, format = track->format, first = track->first]
    {
        player->start_prepared(session, format, first);
    }, Qt::QueuedConnection);
    resume_decoding(track->session);
    on_cover_art_ready(track->session, track->cover);
    on_lyrics_ready(track->session, track->lyrics);
    if (!track->metadata.isEmpty()) on_metadata_ready(track->session, track->metadata);
    if (current_session_id_ == track->session) emit track_info_ready(track->duration_ms);
}

void playback_controller::play_file(const QString& file_path, qint64 start_position_ms)
{
    const QFileInfo file_info(file_path);
    if (!file_info.isFile())
    {
        stop();
        LOG_WARN("文件不存在 file {}", file_path.toStdString());
        emit file_unavailable(file_path);
        return;
    }

    if (player_ && player_->driver_changed()) stop();
    const bool prepared = start_position_ms == 0 && player_ && next_ && next_->first && next_->matches(file_info);
    if (player_ && (is_media_loaded_ || !prepared))
    {
        player_->request_stop(current_session_id_);
        QMetaObject::invokeMethod(player_, &audio_player::retire_stream, Qt::QueuedConnection);
    }
    if (!prepared) cancel_preparation();
    reset_session();
    if (prepared)
    {
        activate_prepared();
        return;
    }
    playback_start_position_ms_ = qMax<qint64>(0, start_position_ms);
    current_session_id_ = ++session_id_counter_;
    LOG_INFO("开始播放 session {} file {} start_ms {}", current_session_id_, file_path.toStdString(), playback_start_position_ms_);

    const auto session = current_session_id_;
    // 让解码线程探测格式时，界面可以同时更新曲目并保存进度。
    QMetaObject::invokeMethod(decoder_, [this, decoder = decoder_, session, file_path]
    {
        if (session == session_id_counter_.load()) decoder->start_decoding(session, file_path);
    }, Qt::QueuedConnection);
    emit playback_started(file_path, file_info.fileName());
}

void playback_controller::load_track_info(const QString& file_path)
{
    stop();
    current_session_id_ = ++session_id_counter_;
    LOG_DEBUG("读取歌曲信息 session {} file {}", current_session_id_, file_path.toStdString());
    QMetaObject::invokeMethod(decoder_,
                              "start_decoding",
                              Qt::QueuedConnection,
                              Q_ARG(qint64, current_session_id_),
                              Q_ARG(QString, file_path),
                              Q_ARG(bool, true));
}

void playback_controller::stop()
{
    cancel_preparation();
    if (!is_media_loaded_ && !is_playing_ && current_session_id_ == 0 && player_thread_ == nullptr)
    {
        return;
    }
    LOG_INFO("停止播放 session {}", current_session_id_);
    if (player_ != nullptr)
    {
        player_->request_stop(current_session_id_);
    }
    QMetaObject::invokeMethod(decoder_, "shutdown", Qt::BlockingQueuedConnection);

    cleanup_player();
    reset_session();
}

void playback_controller::reset_session()
{
    is_playing_ = false;
    is_media_loaded_ = false;
    is_paused_ = false;
    in_handoff_window_ = false;
    total_duration_ms_ = 0;
    last_position_ms_ = 0;
    seek_target_ms_.reset();
    pending_error_.reset();
    playback_start_position_ms_ = 0;
    current_session_id_ = 0;
}

void playback_controller::set_background(bool value)
{
    if (background_ == value) return;
    background_ = value;
    if (player_)
        QMetaObject::invokeMethod(player_, [player = player_, value] { player->set_background(value); }, Qt::QueuedConnection);
}

void playback_controller::pause_resume()
{
    if (!is_media_loaded_)
    {
        LOG_DEBUG("忽略暂停或恢复 媒体未加载");
        return;
    }
    if (pending_error_ && !is_playing_)
    {
        report_pending_error();
        return;
    }
    is_paused_ = !is_paused_;

    if (is_paused_)
    {
        in_handoff_window_ = false;
        LOG_INFO("暂停 session {}", current_session_id_);
        QMetaObject::invokeMethod(player_, "pause_feeding", Qt::QueuedConnection, Q_ARG(qint64, current_session_id_));
    }
    else if (!seek_target_ms_)
    {
        LOG_INFO("恢复 session {}", current_session_id_);
        QMetaObject::invokeMethod(player_, "resume_feeding", Qt::QueuedConnection, Q_ARG(qint64, current_session_id_));
    }
    emit playback_paused(is_paused_);
}

void playback_controller::seek(qint64 position_ms)
{
    if (!is_media_loaded_)
    {
        LOG_DEBUG("忽略跳转 媒体未加载 target_ms {}", position_ms);
        return;
    }
    if (pending_error_ && !is_playing_)
    {
        report_pending_error();
        return;
    }

    if (std::exchange(seek_target_ms_, position_ms)) return;

    in_handoff_window_ = false;
    cancel_preparation();

    if (player_ != nullptr)
    {
        QMetaObject::invokeMethod(player_, "pause_feeding", Qt::QueuedConnection, Q_ARG(qint64, current_session_id_));
    }

    // 同一批输入只让解码器定位最后一次。切歌后旧回调不能取走新会话的目标。
    QMetaObject::invokeMethod(this, [this, session = current_session_id_]
    {
        if (session == current_session_id_) dispatch_seek();
    }, Qt::QueuedConnection);
}

void playback_controller::dispatch_seek()
{
    dispatched_seek_ms_ = *seek_target_ms_;
    LOG_INFO("跳转 session {} target_ms {}", current_session_id_, dispatched_seek_ms_);
    QMetaObject::invokeMethod(decoder_, "seek", Qt::QueuedConnection, Q_ARG(qint64, current_session_id_), Q_ARG(qint64, dispatched_seek_ms_));
}

void playback_controller::set_normalization_gain(float factor)
{
    if (factor == normalization_gain_) return;
    normalization_gain_ = factor;
    if (player_ != nullptr)
        QMetaObject::invokeMethod(player_, "set_normalization_gain", Qt::QueuedConnection, Q_ARG(float, factor));
}

void playback_controller::set_volume(int volume_percent)
{
    cached_volume_ = volume_percent;
    if (player_ != nullptr)
    {
        QMetaObject::invokeMethod(player_, "set_volume", Qt::QueuedConnection, Q_ARG(int, volume_percent));
    }
}

void playback_controller::on_duration_ready(qint64 session_id, qint64 duration_ms, const pcm_format& format)
{
    if (next_ && next_->session == session_id)
    {
        next_->duration_ms = duration_ms;
        next_->format = format;
        return;
    }
    if (session_id != current_session_id_)
    {
        LOG_DEBUG("忽略过期会话的音频信息 session {} current {}", session_id, current_session_id_);
        return;
    }
    LOG_DEBUG("收到音频信息 session {} duration_ms {}", session_id, duration_ms);
    output_format_ = format;
    total_duration_ms_ = duration_ms;
    is_media_loaded_ = true;
    emit track_info_ready(duration_ms);

    if (session_id != current_session_id_) return;
    if (!player_) create_player();
    QMetaObject::invokeMethod(player_, "start_playback", Qt::QueuedConnection,
                              Q_ARG(qint64, session_id), Q_ARG(pcm_format, format));
}

void playback_controller::create_player()
{
    player_thread_ = new QThread(this);
    player_ = new audio_player();
    player_->set_background(background_);
    player_->set_normalization_gain(normalization_gain_);
    player_->set_volume(cached_volume_);

    player_->moveToThread(player_thread_);

    connect_stream();
    connect(player_, &audio_player::progress_update, this, &playback_controller::on_progress_update, Qt::QueuedConnection);
    connect(player_, &audio_player::approaching_end, this, [this](qint64 session)
    {
        if (session != current_session_id_ || is_paused_ || seek_target_ms_ || !is_media_loaded_) return;
        in_handoff_window_ = true;
        if (next_ && next_->first) emit approaching_end();
    });
    connect(player_, &audio_player::playback_finished, this, &playback_controller::on_playback_completed, Qt::QueuedConnection);
    connect(player_, &audio_player::playback_ready, this, &playback_controller::on_player_ready, Qt::QueuedConnection);
    connect(player_, &audio_player::playback_error, this,
            [this](qint64 session_id, const QString& message, const QString& detail) { fail_session("播放器", session_id, message, detail); }, Qt::QueuedConnection);
    connect(player_, &audio_player::seek_handled, this, &playback_controller::on_player_seek_handled, Qt::QueuedConnection);
    connect(player_, &audio_player::buffer_level_low, this, &playback_controller::on_buffer_level_low, Qt::QueuedConnection);
    connect(player_thread_, &QThread::finished, player_, &QObject::deleteLater);

    player_thread_->start();
    player_thread_->setPriority(QThread::TimeCriticalPriority);
}

void playback_controller::on_player_ready(qint64 session_id)
{
    if (session_id != current_session_id_ || !is_media_loaded_ || seek_target_ms_)
    {
        return;
    }

    if (playback_start_position_ms_ > 0)
    {
        const qint64 position_ms = total_duration_ms_ > 0
                                      ? qMin(playback_start_position_ms_, total_duration_ms_)
                                      : playback_start_position_ms_;
        playback_start_position_ms_ = 0;
        seek(position_ms);
        return;
    }

    LOG_DEBUG("播放器就绪 session {}", session_id);
    resume_decoding(session_id);
}

void playback_controller::resume_decoding(qint64 session_id)
{
    if (session_id != current_session_id_ || !is_media_loaded_ || seek_target_ms_)
    {
        return;
    }
    LOG_DEBUG("开始填充缓冲区 session {}", session_id);
    is_playing_ = true;
    QMetaObject::invokeMethod(decoder_, "resume_decoding", Qt::QueuedConnection);
}

void playback_controller::fail_session(const char* source, qint64 session_id, const QString& error_message, const QString& detail)
{
    if (session_id != current_session_id_)
    {
        return;
    }
    LOG_ERROR("{}错误 session {} error {} detail {}", source, session_id, error_message.toStdString(), detail.toStdString());
    emit playback_error(error_message, detail);
    stop();
}

void playback_controller::on_decoding_error(qint64 session_id, const QString& error_message, const QString& detail)
{
    if (session_id != current_session_id_)
    {
        return;
    }
    if (!is_media_loaded_)
    {
        fail_session("解码器", session_id, error_message, detail);
        return;
    }
    LOG_WARN("解码中断 播完缓冲后报告 session {} error {}", session_id, error_message.toStdString());
    pending_error_ = {error_message, detail};
    // 空包让播放器在缓冲播完后发出播放结束。
    QMetaObject::invokeMethod(player_, [player = player_, session_id] { player->enqueue_packet(session_id, nullptr); }, Qt::QueuedConnection);
}

void playback_controller::report_pending_error()
{
    const auto [error_message, detail] = *std::exchange(pending_error_, std::nullopt);
    fail_session("解码器", current_session_id_, error_message, detail);
}

void playback_controller::on_buffer_level_low(qint64 session_id)
{
    if (session_id != current_session_id_ || !is_playing_ || seek_target_ms_)
    {
        return;
    }
    LOG_TRACE("缓冲区低水位 继续解码 session {}", session_id);
    QMetaObject::invokeMethod(decoder_, "resume_decoding", Qt::QueuedConnection);
}

void playback_controller::on_progress_update(qint64 session_id, qint64 current_ms)
{
    if (session_id != current_session_id_ || !is_playing_ || is_paused_ || seek_target_ms_)
    {
        return;
    }
    last_position_ms_ = current_ms;
    emit progress_updated(current_ms, total_duration_ms_);
}

void playback_controller::on_playback_completed(qint64 session_id)
{
    if (session_id != current_session_id_)
    {
        LOG_DEBUG("忽略过期会话的播放结束 session {} current {}", session_id, current_session_id_);
        return;
    }
    if (!is_media_loaded_ || seek_target_ms_) return;
    if (pending_error_)
    {
        is_playing_ = false;
        // 暂停中不报错跳歌，等恢复或跳转时再报告。
        if (!is_paused_)
        {
            report_pending_error();
        }
        return;
    }
    if (is_paused_) return;
    LOG_INFO("播放完成 session {} position_ms {} duration_ms {}", session_id, last_position_ms_, total_duration_ms_);
    is_playing_ = false;
    is_media_loaded_ = false;
    in_handoff_window_ = false;
    emit playback_finished();
}

void playback_controller::on_decoder_seek_finished(qint64 session_id, qint64 actual_seek_ms)
{
    if (session_id != current_session_id_ || !is_media_loaded_ || !seek_target_ms_)
    {
        return;
    }
    if (actual_seek_ms < 0)
    {
        LOG_WARN("跳转失败 session {}", session_id);
        if (*seek_target_ms_ != dispatched_seek_ms_)
        {
            dispatch_seek();
            return;
        }
        seek_target_ms_.reset();
        resume_decoding(session_id);
        if (!is_paused_ && player_ != nullptr)
        {
            QMetaObject::invokeMethod(player_, "resume_feeding", Qt::QueuedConnection, Q_ARG(qint64, session_id));
        }
        emit seek_finished(false);
        return;
    }

    LOG_DEBUG("解码器跳转完成 session {} actual_ms {}", session_id, actual_seek_ms);
    // 跳转后重新解码，先前的错误不再有效。
    pending_error_.reset();
    last_position_ms_ = actual_seek_ms;
    QMetaObject::invokeMethod(player_, "handle_seek", Qt::QueuedConnection,
                              Q_ARG(qint64, session_id), Q_ARG(qint64, actual_seek_ms));
}

void playback_controller::on_player_seek_handled(qint64 session_id)
{
    if (session_id != current_session_id_ || !is_media_loaded_ || !seek_target_ms_)
    {
        return;
    }
    if (*seek_target_ms_ != dispatched_seek_ms_)
    {
        dispatch_seek();
        return;
    }

    seek_target_ms_.reset();
    if (!is_paused_)
    {
        QMetaObject::invokeMethod(player_, "resume_feeding", Qt::QueuedConnection, Q_ARG(qint64, session_id));
    }
    resume_decoding(session_id);
    emit seek_completed(last_position_ms_);
    if (session_id == current_session_id_ && !seek_target_ms_) emit seek_finished(true);
}

void playback_controller::on_metadata_ready(qint64 session_id, const QMap<QString, QString>& metadata)
{
    if (next_ && next_->session == session_id)
    {
        next_->metadata = metadata;
        return;
    }
    if (session_id != current_session_id_)
    {
        return;
    }
    LOG_DEBUG("收到元数据 session {} tags {}", session_id, metadata.size());
    emit metadata_ready(metadata);
}

void playback_controller::on_cover_art_ready(qint64 session_id, const QByteArray& image_data)
{
    if (next_ && next_->session == session_id)
    {
        next_->cover = image_data;
        return;
    }
    if (session_id != current_session_id_)
    {
        return;
    }
    LOG_DEBUG("收到封面 session {} bytes {}", session_id, image_data.size());
    emit cover_art_ready(image_data);
}

void playback_controller::on_lyrics_ready(qint64 session_id, const QList<LyricLine>& lyrics)
{
    if (next_ && next_->session == session_id)
    {
        next_->lyrics = lyrics;
        return;
    }
    if (session_id != current_session_id_)
    {
        return;
    }
    LOG_DEBUG("收到歌词 session {} lines {}", session_id, lyrics.size());
    emit lyrics_updated(lyrics);
}

void playback_controller::cleanup_player()
{
    if (player_thread_ != nullptr)
    {
        if (player_ != nullptr)
        {
            QMetaObject::invokeMethod(player_, "stop_playback", Qt::BlockingQueuedConnection);
        }
        player_thread_->quit();
        player_thread_->wait();
        player_thread_->deleteLater();
        player_thread_ = nullptr;
        player_ = nullptr;
        LOG_DEBUG("播放器线程已清理");
    }
}
