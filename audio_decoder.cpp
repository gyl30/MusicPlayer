#include <QMetaObject>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "log.h"
#include "scoped_exit.h"
#include "audio_decoder.h"
#include "ffmpeg_error.h"
#include "wav_probe.h"
#include "lyrics_parser.h"
#include "tag_text.h"

// 更低的采样率音频设备通常不支持，重采样到该值。
constexpr int kMinOutputSampleRate = 8000;
// 损坏的帧头可能写成几赫兹，一帧就会被重采样放大到数 GB；正常的采样率变化远小于该倍数。
constexpr int kMaxUpsampleRatio = 64;
// 约 127 年。在此范围内，换算回任何时间基以及后续加减都不会溢出。
constexpr qint64 kMaxTimeMs = 4'000'000'000'000;

// 换算为毫秒；未知、溢出或超出合理范围时返回 AV_NOPTS_VALUE。
static qint64 to_milliseconds(int64_t value, AVRational time_base)
{
    if (value == AV_NOPTS_VALUE)
    {
        return AV_NOPTS_VALUE;
    }
    const qint64 ms = av_rescale_q_rnd(value, time_base, {1, 1000}, AV_ROUND_ZERO);
    return ms >= -kMaxTimeMs && ms <= kMaxTimeMs ? ms : AV_NOPTS_VALUE;
}

// SDL 不支持的声道数下混为立体声。
static int output_channel_count(int channels)
{
    switch (channels)
    {
        case 1:
        case 2:
        case 4:
        case 6:
        case 7:
        case 8:
            return channels;
        default:
            return 2;
    }
}

// 同目录同名的 .lrc 或 .LRC 文件内容，不存在时为空。
static QString read_external_lyrics(const QString& audio_path, QList<QFileInfo>* sidecars)
{
    const QFileInfo info(audio_path);
    const QString base = info.dir().filePath(info.completeBaseName());
    for (const QString& path : {base + ".lrc", base + ".LRC"})
    {
        QFile file(path);
        if (file.open(QFile::ReadOnly))
        {
            if (sidecars) sidecars->emplaceBack(file).stat();
            return decode_text_file(file.readAll());
        }
    }
    return {};
}

// 音频所在目录中的封面图片，没有内嵌封面时使用；按常见文件名的优先顺序选择。
static QByteArray read_folder_cover(const QString& audio_path, QList<QFileInfo>* sidecars)
{
    const QDir dir = QFileInfo(audio_path).dir();
    const QStringList images = dir.entryList({"*.jpg", "*.jpeg", "*.png"}, QDir::Files);
    for (const char* name : {"cover", "folder", "front", "album"})
    {
        for (const QString& image : images)
        {
            if (QFileInfo(image).completeBaseName().compare(QLatin1String(name), Qt::CaseInsensitive) != 0) continue;
            QFile file(dir.filePath(image));
            if (!file.open(QFile::ReadOnly)) continue;
            if (sidecars) sidecars->emplaceBack(file).stat();
            return file.readAll();
        }
    }
    return {};
}

static int decode_interrupt_cb(void* ctx)
{
    auto* decoder = static_cast<audio_decoder*>(ctx);
    return decoder->is_aborted() ? 1 : 0;
}

audio_decoder::audio_decoder(QObject* parent) : QObject(parent) {}

audio_decoder::~audio_decoder() { shutdown(); }

void audio_decoder::shutdown()
{
    abort_request_ = true;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!is_running_)
        {
            return;
        }
        is_running_ = false;
        is_paused_ = false;
    }
    wait_cv_.notify_all();

    if (worker_thread_.joinable())
    {
        worker_thread_.join();
    }

    first_packet_.reset();
    close_audio_context();
}

void audio_decoder::start_decoding(qint64 session_id, const QString& file, bool info_only)
{
    begin_session(session_id, file, info_only ? mode::metadata : mode::playback);
}

void audio_decoder::prepare_decoding(qint64 session_id, const QString& file, pcm_format output)
{
    begin_session(session_id, file, mode::preload, output);
}

void audio_decoder::begin_session(qint64 session_id, const QString& file, mode purpose, pcm_format output)
{
    shutdown();

    session_id_ = session_id;
    file_path_ = file;
    purpose_ = purpose;
    target_format_ = output;
    sidecars_.clear();
    if (purpose == mode::preload) first_packet_ = std::make_shared<audio_packet>();
    is_running_ = true;
    abort_request_ = false;
    is_paused_ = purpose != mode::preload;
    seek_requested_ = false;
    seek_target_exact_ms_ = -1;

    accumulated_ms_ = 0;
    start_time_offset_ms_ = 0;
    first_frame_processed_ = false;

    worker_thread_ = std::thread(&audio_decoder::decoding_loop, this);
}

void audio_decoder::publish_prepared_audio()
{
    pause_decoding();
    emit first_packet_ready(session_id_, first_packet_, sidecars_);
    first_packet_.reset();
}

void audio_decoder::resume_decoding()
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!is_running_)
        {
            return;
        }
        if (!is_paused_)
        {
            return;
        }

        is_paused_ = false;
    }
    wait_cv_.notify_one();
}

void audio_decoder::pause_decoding()
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!is_running_)
    {
        return;
    }
    is_paused_ = true;
}

void audio_decoder::seek(qint64 session_id, qint64 position_ms)
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!is_running_ || session_id != session_id_)
        {
            return;
        }
        seek_session_id_ = session_id;
        seek_position_ms_ = position_ms;
        seek_requested_ = true;
        is_paused_ = true;
    }
    wait_cv_.notify_one();
}

void audio_decoder::decoding_loop()
{
    const bool opened = open_audio_context(file_path_);
    if (purpose_ == mode::metadata)
    {
        return;
    }
    if (!opened)
    {
        emit decoding_error(session_id_, QStringLiteral("无法打开音频文件"));
        return;
    }

    // MP3 去掉编码延迟后，首帧可能只剩约 1 毫秒。
    const auto preload_frames = static_cast<quint64>(target_format_.sample_rate) * kHandoffWindowMs / 1000;
    const auto preload_bytes = preload_frames * target_format_.bytes_per_frame();
    bool has_output = false;
    int decode_error = 0;
    int read_error = 0;

    while (is_running_)
    {
        {
            std::unique_lock<std::mutex> lock(state_mutex_);
            wait_cv_.wait(lock, [this] { return (!is_paused_ || seek_requested_ || !is_running_); });

            if (!is_running_)
            {
                break;
            }
        }

        bool do_seek = false;
        qint64 target_ms = 0;
        qint64 target_sess = 0;

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (seek_requested_)
            {
                do_seek = true;
                target_ms = seek_position_ms_;
                target_sess = seek_session_id_;
                seek_requested_ = false;
            }
        }

        if (do_seek)
        {
            if (format_ctx_ != nullptr)
            {
                if (!first_frame_processed_)
                {
                    AVStream* audio_stream = format_ctx_->streams[audio_stream_index_];
                    const qint64 start_ms = to_milliseconds(audio_stream->start_time, time_base_);
                    start_time_offset_ms_ = start_ms != AV_NOPTS_VALUE ? start_ms : 0;
                    first_frame_processed_ = true;
                    LOG_DEBUG("跳转时间基准 session {} offset_ms {}", session_id_, start_time_offset_ms_);
                }

                const qint64 seek_target_ts = av_rescale_q(target_ms + start_time_offset_ms_, {1, 1000}, time_base_);
                int ret = avformat_seek_file(format_ctx_, audio_stream_index_, INT64_MIN, seek_target_ts, seek_target_ts, 0);

                if (ret < 0)
                {
                    ret = avformat_seek_file(format_ctx_, audio_stream_index_, INT64_MIN, seek_target_ts, INT64_MAX, 0);
                }

                qint64 actual_ms = target_ms;

                if (ret < 0)
                {
                    LOG_WARN("解码器跳转失败 session {} target_ms {} error {}", target_sess, target_ms, ffmpeg_error_string(ret));
                    actual_ms = -1;
                    seek_target_exact_ms_ = -1;
                }
                else
                {
                    avcodec_flush_buffers(codec_ctx_);
                    // 丢弃跳转前的余量，下一帧会重新配置重采样器。
                    swr_close(swr_ctx_);
                    // 清除先前的读取错误，否则重新读到文件末尾时会再次报告。
                    read_error = 0;
                    if (format_ctx_->pb != nullptr)
                    {
                        format_ctx_->pb->error = 0;
                    }
                    accumulated_ms_ = target_ms;
                    seek_target_exact_ms_ = target_ms;
                }

                emit seek_finished(target_sess, actual_ms);
            }
            continue;
        }

        int receive_ret = avcodec_receive_frame(codec_ctx_, frame_);

        if (receive_ret == 0)
        {
            const int process_ret = process_frame(frame_);
            if (process_ret < 0)
            {
                decode_error = process_ret;
            }
            else
            {
                has_output = true;
            }
            continue;
        }

        if (receive_ret == AVERROR_EOF)
        {
            // 个别坏帧可以跳过，但没有一帧能播放时必须报错，否则只是静默结束。
            if (read_error == 0 && !has_output && decode_error < 0)
            {
                emit decoding_error(session_id_, QStringLiteral("音频解码失败"), QString::fromStdString(ffmpeg_error_string(decode_error)));
            }
            else
            {
                flush_resampler();
                if (read_error < 0)
                {
                    emit decoding_error(session_id_, QStringLiteral("读取音频数据失败"), QString::fromStdString(ffmpeg_error_string(read_error)));
                }
                else if (first_packet_ && !first_packet_->data.empty())
                {
                    publish_prepared_audio();
                    continue;
                }
                else
                {
                    emit packet_ready(session_id_, nullptr);
                }
            }

            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                is_paused_ = true;
            }
            continue;
        }

        if (receive_ret != AVERROR(EAGAIN))
        {
            // 出错的数据已被解码器丢弃，继续取后面的帧。
            LOG_WARN("解码音频帧失败 session {} error {}", session_id_, ffmpeg_error_string(receive_ret));
            decode_error = receive_ret;
            continue;
        }

        int read_ret = av_read_frame(format_ctx_, packet_);
        if (read_ret < 0)
        {
            if (read_ret != AVERROR_EOF)
            {
                if (is_aborted())
                {
                    break;
                }
                // 先取完解码器中剩余的声音再报告。
                read_error = read_ret;
            }
            avcodec_send_packet(codec_ctx_, nullptr);
            continue;
        }

        DEFER(av_packet_unref(packet_));

        if (packet_->stream_index == audio_stream_index_)
        {
            int send_ret = avcodec_send_packet(codec_ctx_, packet_);
            if (send_ret < 0)
            {
                LOG_WARN("送入解码器失败 session {} error {}", session_id_, ffmpeg_error_string(send_ret));
                decode_error = send_ret;
            }
            else if (first_packet_ && first_packet_->data.size() >= preload_bytes)
            {
                publish_prepared_audio();
            }
        }
    }
}
bool audio_decoder::open_audio_context(const QString& file_path)
{
    close_audio_context();
    auto guard = make_scoped_exit([this]() { close_audio_context(); });
    const auto fail = [this, &file_path](const char* step, const std::string& error = {})
    {
        LOG_ERROR("打开音频失败 session {} file {} step {} error {}", session_id_, file_path.toStdString(), step, error);
        return false;
    };

    format_ctx_ = avformat_alloc_context();
    if (format_ctx_ == nullptr)
    {
        return fail("avformat_alloc_context");
    }

    format_ctx_->interrupt_callback.callback = decode_interrupt_cb;
    format_ctx_->interrupt_callback.opaque = this;

    int ret = avformat_open_input(&format_ctx_, file_path.toUtf8().constData(), nullptr, nullptr);
    if (ret != 0)
    {
        return fail("avformat_open_input", ffmpeg_error_string(ret));
    }

    ret = find_audio_stream_info(format_ctx_, file_path);
    if (ret < 0)
    {
        return fail("avformat_find_stream_info", ffmpeg_error_string(ret));
    }

    if (first_packet_) sidecars_.emplaceBack(QFileInfo(file_path).absolutePath()).stat();
    QByteArray cover;
    for (unsigned int i = 0; i < format_ctx_->nb_streams && cover.isEmpty(); i++)
    {
        AVStream* st = format_ctx_->streams[i];
        if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0 && st->attached_pic.data != nullptr && st->attached_pic.size > 0)
        {
            cover = QByteArray(reinterpret_cast<const char*>(st->attached_pic.data), st->attached_pic.size);
        }
    }
    if (cover.isEmpty())
    {
        cover = read_folder_cover(file_path, first_packet_ ? &sidecars_ : nullptr);
    }
    // 没有封面时也要通知，界面据此换上默认封面。
    emit cover_art_ready(session_id_, cover);

    audio_stream_index_ = av_find_best_stream(format_ctx_, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audio_stream_index_ < 0)
    {
        return fail("av_find_best_stream", ffmpeg_error_string(audio_stream_index_));
    }

    AVStream* audio_stream = format_ctx_->streams[audio_stream_index_];
    time_base_ = audio_stream->time_base;

    process_metadata_and_lyrics(format_ctx_->metadata, audio_stream->metadata);
    if (purpose_ == mode::metadata)
    {
        return true;
    }

    const AVCodec* codec = avcodec_find_decoder(audio_stream->codecpar->codec_id);
    if (codec == nullptr)
    {
        return fail("avcodec_find_decoder", avcodec_get_name(audio_stream->codecpar->codec_id));
    }

    codec_ctx_ = avcodec_alloc_context3(codec);
    if (codec_ctx_ == nullptr)
    {
        return fail("avcodec_alloc_context3");
    }

    ret = avcodec_parameters_to_context(codec_ctx_, audio_stream->codecpar);
    if (ret < 0)
    {
        return fail("avcodec_parameters_to_context", ffmpeg_error_string(ret));
    }

    ret = avcodec_open2(codec_ctx_, codec, nullptr);
    if (ret < 0)
    {
        return fail("avcodec_open2", ffmpeg_error_string(ret));
    }

    if (codec_ctx_->sample_rate > 0 && codec_ctx_->sample_rate < kMinOutputSampleRate / kMaxUpsampleRatio)
        return fail("sample_rate", std::to_string(codec_ctx_->sample_rate));

    const int channels = codec_ctx_->ch_layout.nb_channels;
    const bool compatible = target_format_.sample_rate >= 44100 && target_format_.sample_rate <= 96000 &&
                            codec_ctx_->sample_rate >= kMinOutputSampleRate &&
                            (target_format_.channels == channels || (channels == 1 && target_format_.channels == 2));
    if (!compatible)
        target_format_ = {std::max(codec_ctx_->sample_rate, kMinOutputSampleRate), output_channel_count(channels)};

    AVChannelLayout target_ch_layout;
    av_channel_layout_default(&target_ch_layout, target_format_.channels);

    ret = swr_alloc_set_opts2(&swr_ctx_,
                              &target_ch_layout,
                              AV_SAMPLE_FMT_S16,
                              target_format_.sample_rate,
                              &codec_ctx_->ch_layout,
                              codec_ctx_->sample_fmt,
                              codec_ctx_->sample_rate,
                              0,
                              nullptr);
    if (ret != 0)
    {
        return fail("swr_alloc_set_opts2", ffmpeg_error_string(ret));
    }
    if (channels == 1 && target_format_.channels == 2)
    {
        const double duplicate[] = {1.0, 1.0};
        ret = swr_set_matrix(swr_ctx_, duplicate, 1);
        if (ret < 0) return fail("swr_set_matrix", ffmpeg_error_string(ret));
    }
    ret = swr_init(swr_ctx_);
    if (ret != 0)
    {
        return fail("swr_init", ffmpeg_error_string(ret));
    }

    frame_ = av_frame_alloc();
    converted_frame_ = av_frame_alloc();
    packet_ = av_packet_alloc();
    if (frame_ == nullptr || converted_frame_ == nullptr || packet_ == nullptr)
    {
        return fail("av_frame_alloc");
    }

    qint64 duration_ms = to_milliseconds(format_ctx_->duration, {1, AV_TIME_BASE});
    if (duration_ms <= 0)
    {
        duration_ms = std::max<qint64>(to_milliseconds(audio_stream->duration, time_base_), 0);
    }
    LOG_INFO("音频已打开 session {} format {} codec {} sample_rate {} channels {} sample_fmt {} duration_ms {}",
             session_id_,
             format_ctx_->iformat->name,
             codec->name,
             codec_ctx_->sample_rate,
             codec_ctx_->ch_layout.nb_channels,
             av_get_sample_fmt_name(codec_ctx_->sample_fmt),
             duration_ms);
    emit duration_ready(session_id_, duration_ms, target_format_);

    guard.dismiss();
    return true;
}

int audio_decoder::process_frame(AVFrame* frame)
{
    // MP3 解码器在参数变化后的第一帧上仍标注旧采样率，上下文中的值才是这一帧的。
    frame->sample_rate = codec_ctx_->sample_rate;

    if (frame->sample_rate < target_format_.sample_rate / kMaxUpsampleRatio)
    {
        LOG_WARN("跳过采样率异常的音频帧 session {} sample_rate {}", session_id_, frame->sample_rate);
        return AVERROR_INVALIDDATA;
    }

    qint64 timestamp_ms = accumulated_ms_;
    const qint64 raw_timestamp_ms = to_milliseconds(frame->pts, time_base_);
    if (raw_timestamp_ms != AV_NOPTS_VALUE)
    {
        if (!first_frame_processed_)
        {
            start_time_offset_ms_ = raw_timestamp_ms;
            first_frame_processed_ = true;
        }
        timestamp_ms = raw_timestamp_ms - start_time_offset_ms_;
    }

    // 重采样器初始化后保存的是补全的布局，未指定的布局会被它当作每帧都在变化。
    if (frame->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
    {
        av_channel_layout_default(&frame->ch_layout, frame->ch_layout.nb_channels);
    }

    qint64 buffered_ms = swr_is_initialized(swr_ctx_) != 0 ? swr_get_delay(swr_ctx_, 1000) : 0;
    int ret = convert_frame(frame);
    if (ret == AVERROR_INPUT_CHANGED)
    {
        LOG_INFO("音频参数变化 session {} sample_rate {} channels {} sample_fmt {}",
                 session_id_,
                 frame->sample_rate,
                 frame->ch_layout.nb_channels,
                 av_get_sample_fmt_name(static_cast<AVSampleFormat>(frame->format)));
        flush_resampler();
        swr_close(swr_ctx_);
        buffered_ms = 0;
        ret = convert_frame(frame);
    }
    if (ret < 0)
    {
        LOG_WARN("转换音频帧失败 session {} error {}", session_id_, ffmpeg_error_string(ret));
        return ret;
    }

    accumulated_ms_ = timestamp_ms + static_cast<qint64>(frame->nb_samples) * 1000 / frame->sample_rate;
    emit_converted(timestamp_ms - buffered_ms);
    return 0;
}

// 重采样器未初始化时按 frame 的参数配置；frame 为空时取出余量。
int audio_decoder::convert_frame(const AVFrame* frame)
{
    av_frame_unref(converted_frame_);
    converted_frame_->format = AV_SAMPLE_FMT_S16;
    converted_frame_->sample_rate = target_format_.sample_rate;
    av_channel_layout_default(&converted_frame_->ch_layout, target_format_.channels);
    return swr_convert_frame(swr_ctx_, converted_frame_, frame);
}

void audio_decoder::flush_resampler()
{
    while (swr_is_initialized(swr_ctx_) != 0)
    {
        const qint64 timestamp_ms = accumulated_ms_ - swr_get_delay(swr_ctx_, 1000);
        if (convert_frame(nullptr) < 0 || converted_frame_->nb_samples == 0)
        {
            break;
        }
        emit_converted(timestamp_ms);
    }
}

void audio_decoder::emit_converted(qint64 timestamp_ms)
{
    const int converted_samples = converted_frame_->nb_samples;
    const int bytes_per_frame = target_format_.bytes_per_frame();
    if (converted_samples <= 0 || bytes_per_frame <= 0)
    {
        return;
    }

    timestamp_ms = std::max<qint64>(timestamp_ms, 0);

    const uint8_t* packet_data = converted_frame_->data[0];
    qint64 packet_size = static_cast<qint64>(converted_samples) * bytes_per_frame;

    if (seek_target_exact_ms_ >= 0)
    {
        const qint64 frame_duration_ms = (static_cast<qint64>(converted_samples) * 1000) / target_format_.sample_rate;
        const qint64 packet_end_ms = timestamp_ms + frame_duration_ms;
        if (packet_end_ms <= seek_target_exact_ms_)
        {
            return;
        }

        if (timestamp_ms < seek_target_exact_ms_)
        {
            qint64 samples_to_skip = ((seek_target_exact_ms_ - timestamp_ms) * target_format_.sample_rate) / 1000;
            samples_to_skip = qBound<qint64>(0, samples_to_skip, static_cast<qint64>(converted_samples));
            const qint64 bytes_to_skip = samples_to_skip * bytes_per_frame;
            if (bytes_to_skip >= packet_size)
            {
                return;
            }

            packet_data += bytes_to_skip;
            packet_size -= bytes_to_skip;
            timestamp_ms = seek_target_exact_ms_;
        }

        seek_target_exact_ms_ = -1;
    }

    if (first_packet_)
    {
        if (first_packet_->data.empty()) first_packet_->ms = timestamp_ms;
        first_packet_->data.insert(first_packet_->data.end(), packet_data, packet_data + packet_size);
        return;
    }
    auto packet = std::make_shared<audio_packet>();
    packet->data.assign(packet_data, packet_data + packet_size);
    packet->ms = timestamp_ms;
    emit packet_ready(session_id_, packet);
}

void audio_decoder::process_metadata_and_lyrics(AVDictionary* container_metadata, AVDictionary* stream_metadata)
{
    QMap<QString, QString> metadata_map;
    AVDictionaryEntry* tag = nullptr;

    auto populate_map = [&](AVDictionary* dict)
    {
        tag = nullptr;
        while ((tag = av_dict_get(dict, "", tag, AV_DICT_IGNORE_SUFFIX)) != nullptr)
        {
            // FLAC、Ogg 的标签键大小写不固定，统一为小写供界面查找。
            QString key = decode_tag_text(tag->key, format_ctx_->iformat->name).toLower();
            QString value = decode_tag_text(tag->value, format_ctx_->iformat->name);
            metadata_map.insert(key, value);
        }
    };

    populate_map(container_metadata);
    populate_map(stream_metadata);

    QString lrc_text;
    bool lyrics_found = false;
    const QStringList lyrics_keys = {"lyrics", "USLT", "comment"};
    for (const QString& key_prefix : lyrics_keys)
    {
        for (auto it = metadata_map.constKeyValueBegin(); it != metadata_map.constKeyValueEnd(); ++it)
        {
            const QString& key = it->first;
            if (key.compare(key_prefix, Qt::CaseInsensitive) == 0 || (key_prefix == "lyrics" && key.startsWith("lyrics-", Qt::CaseInsensitive)))
            {
                lrc_text = it->second;
                lyrics_found = true;
                break;
            }
        }
        if (lyrics_found)
        {
            break;
        }
    }

    // 与音频同名的 .lrc 通常是用户特意放置的，优先于内嵌歌词。
    QList<LyricLine> parsed_lyrics = lyrics_parser::parse(read_external_lyrics(file_path_, first_packet_ ? &sidecars_ : nullptr));
    if (parsed_lyrics.isEmpty())
    {
        parsed_lyrics = lyrics_parser::parse(lrc_text);
    }
    else
    {
        LOG_DEBUG("使用外置歌词 session {} lines {}", session_id_, parsed_lyrics.size());
    }
    emit lyrics_ready(session_id_, parsed_lyrics);

    if (!metadata_map.isEmpty())
    {
        emit metadata_ready(session_id_, metadata_map);
    }
}

void audio_decoder::close_audio_context()
{
    if (codec_ctx_ != nullptr)
    {
        avcodec_free_context(&codec_ctx_);
        codec_ctx_ = nullptr;
    }
    if (format_ctx_ != nullptr)
    {
        avformat_close_input(&format_ctx_);
        format_ctx_ = nullptr;
    }
    if (swr_ctx_ != nullptr)
    {
        swr_free(&swr_ctx_);
        swr_ctx_ = nullptr;
    }
    if (frame_ != nullptr)
    {
        av_frame_free(&frame_);
        frame_ = nullptr;
    }
    if (converted_frame_ != nullptr)
    {
        av_frame_free(&converted_frame_);
        converted_frame_ = nullptr;
    }
    if (packet_ != nullptr)
    {
        av_packet_free(&packet_);
        packet_ = nullptr;
    }
}
