#include <cmath>
#include <algorithm>
#include <SDL.h>
#include "log.h"
#include "audio_player.h"

constexpr int kProgressUpdateIntervalMs = 50;
constexpr int kBackgroundProgressMs = 300;
constexpr int kBackgroundPollMs = 160;
constexpr int kReleaseAfterPauseMs = 3000;
constexpr int kDrainCheckIntervalMs = 3;
constexpr int kFastDrainWindowMs = 2 * kProgressUpdateIntervalMs;
constexpr int kPacketEnqueueRetryDelayMs = 2;
constexpr int kPacketEnqueueMaxWaitMs = 2000;
constexpr auto kBufferLowWatermarkSeconds = 2L;
constexpr auto kBufferHighWatermarkSeconds = 5L;
constexpr Uint16 kDeviceBufferSamples = 2048;
constexpr Uint16 kShortBufferSamples = 512;
constexpr int kDeviceBufferBaseRate = 44100;

// 关闭设备要等缓冲播完，低采样率时按比例减小，使其时长不超过 44.1 kHz 时的；SDL 建议取 2 的幂。
static Uint16 device_buffer_samples(int sample_rate, int samples_at_base_rate)
{
    int samples = kDeviceBufferSamples;
    while (samples > 1 && samples * static_cast<qint64>(kDeviceBufferBaseRate) > samples_at_base_rate * static_cast<qint64>(sample_rate))
    {
        samples /= 2;
    }
    return static_cast<Uint16>(samples);
}

static qint64 pcm_bytes_per_second(const SDL_AudioSpec& spec)
{
    return static_cast<qint64>(spec.freq) * spec.channels * static_cast<qint64>(sizeof(qint16));
}

// SDL 混音音量只有 0 到 128 级，低音量会被截断成静音，因此直接用浮点增益缩放采样。
static void apply_gain(Uint8* output, const Uint8* input, size_t bytes, float gain)
{
    for (size_t offset = 0; offset + sizeof(Sint16) <= bytes; offset += sizeof(Sint16))
    {
        Sint16 sample = 0;
        SDL_memcpy(&sample, input + offset, sizeof(sample));
        const float scaled = std::round(static_cast<float>(static_cast<Sint16>(SDL_SwapLE16(sample))) * gain);
        sample = static_cast<Sint16>(SDL_SwapLE16(static_cast<Sint16>(std::clamp(scaled, -32768.0F, 32767.0F))));
        SDL_memcpy(output + offset, &sample, sizeof(sample));
    }
}

void audio_player::audio_callback(void* userdata, Uint8* stream, int len)
{
    auto* player = static_cast<audio_player*>(userdata);
    if (player != nullptr)
    {
        player->fill_audio_buffer(stream, len);
    }
}

audio_player::audio_player(QObject* parent) : QObject(parent)
{
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
    {
        LOG_ERROR("初始化 SDL 音频失败 error {}", SDL_GetError());
    }
    else
    {
        LOG_DEBUG("SDL 音频已初始化 driver {}", SDL_GetCurrentAudioDriver() != nullptr ? SDL_GetCurrentAudioDriver() : "");
    }

    release_timer_ = new QTimer(this);
    release_timer_->setSingleShot(true);
    connect(release_timer_, &QTimer::timeout, this, [this]
    {
        if (!is_playing() || progress_timer_->isActive() || !device_id_ || continuation_) return;
        // SDL 暂停时回调线程仍定期唤醒。保留解码队列，恢复时只需重开设备。
        SDL_CloseAudioDevice(device_id_);
        device_id_ = 0;
    });
    progress_timer_ = new QTimer(this);
    connect(progress_timer_, &QTimer::timeout, this, &audio_player::update_progress_ui);
}

audio_player::~audio_player()
{
    stop_playback();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    LOG_DEBUG("音频播放器已销毁");
}

void audio_player::clear_queue()
{
    packet_queue_.consume_all([](const std::shared_ptr<audio_packet>&) {});
    current_packet_.reset();
    continuation_.reset();
    continuation_requested_ = false;
    played_packets_.consume_all([](const std::shared_ptr<audio_packet>&) {});
    approx_buffered_bytes_.store(0);
}

void audio_player::set_normalization_gain(float factor)
{
    normalization_gain_ = factor;
}

void audio_player::set_volume(int volume_percent)
{
    int clamped_percent = qBound(0, volume_percent, 100);
    float gain = std::pow(static_cast<float>(clamped_percent) / 100.0F, 3.0F);

    volume_gain_.store(gain);
    LOG_DEBUG("设置音量 percent {} gain {}", volume_percent, gain);
}

void audio_player::on_playback_completed_internal()
{
    if (!is_playing())
    {
        return;
    }

    LOG_DEBUG("缓冲区已播完 session {}", session_id_);

    progress_timer_->stop();

    if (device_id_ != 0 && !continuation_)
    {
        SDL_PauseAudioDevice(device_id_, 1);
    }

    emit playback_finished(session_id_);
}

void audio_player::start_playback(qint64 session_id, const QAudioFormat& format)
{
    start_prepared(session_id, format, {});
}

bool audio_player::open_device(const QAudioFormat& format)
{
    SDL_AudioSpec desired_spec;
    SDL_zero(desired_spec);
    desired_spec.freq = format.sampleRate();
    desired_spec.channels = static_cast<uint8_t>(format.channelCount());
    desired_spec.format = AUDIO_S16LSB;
    desired_spec.silence = 0;
    const Uint16 fallback_samples = device_buffer_samples(desired_spec.freq, kDeviceBufferSamples);
    desired_spec.samples = device_buffer_samples(desired_spec.freq, kShortBufferSamples);
    desired_spec.callback = audio_callback;
    desired_spec.userdata = this;

    device_id_ = SDL_OpenAudioDevice(nullptr, 0, &desired_spec, &audio_spec_, 0);
    if (device_id_ == 0 && desired_spec.samples != fallback_samples)
    {
        desired_spec.samples = fallback_samples;
        device_id_ = SDL_OpenAudioDevice(nullptr, 0, &desired_spec, &audio_spec_, 0);
    }

    if (device_id_ == 0)
    {
        LOG_ERROR("打开音频设备失败 session {} driver {} sample_rate {} channels {} error {}",
                  session_id_,
                  SDL_GetCurrentAudioDriver() != nullptr ? SDL_GetCurrentAudioDriver() : "",
                  desired_spec.freq,
                  desired_spec.channels,
                  SDL_GetError());
        emit playback_error(session_id_, QStringLiteral("打开音频设备失败"), QString::fromUtf8(SDL_GetError()));
        return false;
    }
    device_format_ = format;
    LOG_INFO("音频设备已打开 session {} driver {} device {} sample_rate {} channels {} format {:#x} buffer_bytes {}",
             session_id_,
             SDL_GetCurrentAudioDriver() != nullptr ? SDL_GetCurrentAudioDriver() : "",
             device_id_,
             audio_spec_.freq,
             audio_spec_.channels,
             audio_spec_.format,
             audio_spec_.size);
    return true;
}

bool audio_player::compatible(const QAudioFormat& format) const
{
    return device_id_ != 0 && audio_spec_.freq == format.sampleRate() && audio_spec_.channels == format.channelCount();
}

void audio_player::set_continuation(qint64 session, const QAudioFormat& format, const std::shared_ptr<audio_packet>& first, float normalization)
{
    if (session != session_id_ || device_id_ == 0) return;
    if (first && (!compatible(format) || !decoder_finished_ || !progress_timer_->isActive())) return;
    SDL_LockAudioDevice(device_id_);
    if (!first || !playback_drained_)
    {
        continuation_ = first;
        continuation_normalization_ = normalization;
    }
    SDL_UnlockAudioDevice(device_id_);
}

void audio_player::start_prepared(qint64 session_id, const QAudioFormat& format, const std::shared_ptr<audio_packet>& first)
{
    if (session_id <= retired_through_.load()) return;
    release_timer_->stop();
    last_notified_ms_ = -1;
    const bool continuing = first && first == continuation_;
    const bool reuse = compatible(format) && (continuing || SDL_GetAudioDeviceStatus(device_id_) == SDL_AUDIO_PAUSED);
    if (!reuse) stop_playback();
    if (continuing) SDL_LockAudioDevice(device_id_);
    session_id_ = session_id;
    if (!reuse && !open_device(format)) return;

    clear_queue();

    playback_start_offset_ms_ = 0;
    bytes_processed_by_device_ = first ? first->bytes_played : 0;
    decoder_finished_ = false;
    playback_drained_ = false;
    underrun_count_ = 0;
    reported_underruns_ = 0;
    previous_buffer_full_ = false;

    const qint64 bytes_per_second = pcm_bytes_per_second(audio_spec_);
    buffer_low_water_mark_ = bytes_per_second * kBufferLowWatermarkSeconds;
    buffer_high_water_mark_ = bytes_per_second * kBufferHighWatermarkSeconds;

    low_water_mark_triggered_.store(true, std::memory_order_relaxed);

    if (first && first->bytes_played < first->data.size())
    {
        current_packet_ = first;
        approx_buffered_bytes_ = first->data.size() - first->bytes_played;
        low_water_mark_triggered_ = false;
    }
    if (continuing) SDL_UnlockAudioDevice(device_id_);
    if (!is_playing()) return;
    progress_timer_->start(kProgressUpdateIntervalMs);
    SDL_PauseAudioDevice(device_id_, 0);

    if (!first) emit playback_ready(session_id_);
}

void audio_player::retire_stream()
{
    release_timer_->stop();
    progress_timer_->stop();
    if (device_id_ != 0) SDL_PauseAudioDevice(device_id_, 1);
    session_id_ = 0;
    clear_queue();
}

void audio_player::stop_playback()
{
    release_timer_->stop();
    if (session_id_ == 0 && device_id_ == 0)
    {
        return;
    }
    LOG_DEBUG("播放器停止 session {}", session_id_);

    progress_timer_->stop();

    if (device_id_ != 0)
    {
        SDL_CloseAudioDevice(device_id_);
        device_id_ = 0;
        LOG_DEBUG("音频设备已关闭 session {}", session_id_);
    }
    session_id_ = 0;
    clear_queue();
}

void audio_player::enqueue_packet(qint64 session_id, const std::shared_ptr<audio_packet>& packet)
{
    if (session_id != session_id_)
    {
        return;
    }

    if (packet == nullptr)
    {
        LOG_DEBUG("解码结束 session {}", session_id_);
        fast_drain_checks_.invalidate();
        decoder_finished_ = true;
        schedule_drain_check();
        return;
    }

    bool queued = false;
    int waited_ms = 0;
    while (session_id == session_id_ && is_playing() && waited_ms <= kPacketEnqueueMaxWaitMs)
    {
        if (packet_queue_.push(packet))
        {
            queued = true;
            break;
        }
        SDL_Delay(kPacketEnqueueRetryDelayMs);
        waited_ms += kPacketEnqueueRetryDelayMs;
    }

    if (!queued)
    {
        LOG_WARN("播放队列已满 丢弃音频包 session {} waited_ms {} ms {}", session_id_, waited_ms, packet->ms);
        return;
    }

    approx_buffered_bytes_.fetch_add(packet->data.size(), std::memory_order_relaxed);
    low_water_mark_triggered_.store(false, std::memory_order_relaxed);

    qint64 current_buffer_size = approx_buffered_bytes_.load(std::memory_order_relaxed);

    if (current_buffer_size >= buffer_high_water_mark_ || packet_queue_.write_available() <= kPacketCapacity / 2)
    {
        LOG_TRACE("缓冲区高水位 暂停解码 session {} buffered_bytes {}", session_id_, current_buffer_size);
        emit buffer_level_high(session_id_);
    }
}

void audio_player::handle_seek(qint64 session_id, qint64 actual_seek_ms)
{
    if (session_id != session_id_ || !is_playing()) return;
    if (device_id_) SDL_LockAudioDevice(device_id_);
    clear_queue();
    playback_start_offset_ms_ = actual_seek_ms;
    bytes_processed_by_device_ = 0;
    decoder_finished_ = false;
    playback_drained_ = false;
    previous_buffer_full_ = false;
    low_water_mark_triggered_.store(true, std::memory_order_relaxed);
    if (device_id_) SDL_UnlockAudioDevice(device_id_);
    progress_timer_->setInterval(kProgressUpdateIntervalMs);

    emit seek_handled(session_id_);
}

void audio_player::pause_feeding(qint64 session_id)
{
    if (session_id != session_id_ || device_id_ == 0)
    {
        return;
    }
    progress_timer_->stop();
    SDL_PauseAudioDevice(device_id_, 1);
    if (!playback_drained_)
    {
        continuation_.reset();
        continuation_requested_ = false;
    }
    // disk 驱动重新打开时会截断已输出的文件。
    if (SDL_strcmp(SDL_GetCurrentAudioDriver(), "disk") != 0) release_timer_->start(kReleaseAfterPauseMs);
    LOG_DEBUG("音频设备已暂停 session {}", session_id_);
}

void audio_player::resume_feeding(qint64 session_id)
{
    if (session_id != session_id_ || !is_playing()) return;
    release_timer_->stop();
    if (!device_id_ && !open_device(device_format_)) return;
    last_notified_ms_ = -1;
    fast_drain_checks_.invalidate();
    if (!playback_drained_) SDL_PauseAudioDevice(device_id_, 0);
    progress_timer_->start(kProgressUpdateIntervalMs);
    schedule_drain_check();
    LOG_DEBUG("音频设备已恢复 session {}", session_id_);
}

void audio_player::fill_audio_buffer(Uint8* stream, int len)
{
    SDL_memset(stream, 0, static_cast<size_t>(len));

    if (!is_playing())
    {
        return;
    }

    Uint8* stream_ptr = stream;
    int bytes_to_fill = len;
    const float volume = volume_gain_.load(std::memory_order_relaxed);
    const float current_gain = volume * normalization_gain_.load(std::memory_order_relaxed);

    while (bytes_to_fill > 0)
    {
        if (!current_packet_ && !packet_queue_.pop(current_packet_))
        {
            break;
        }

        size_t bytes_remaining = current_packet_->data.size() - current_packet_->bytes_played;
        size_t bytes_to_copy = std::min(static_cast<size_t>(bytes_to_fill), bytes_remaining);

        if (bytes_to_copy > 0)
        {
            apply_gain(stream_ptr, current_packet_->data.data() + current_packet_->bytes_played, bytes_to_copy, current_gain);

            stream_ptr += bytes_to_copy;
            bytes_to_fill -= static_cast<int>(bytes_to_copy);
            current_packet_->bytes_played += bytes_to_copy;

            approx_buffered_bytes_.fetch_sub(bytes_to_copy, std::memory_order_relaxed);
            bytes_processed_by_device_.fetch_add(bytes_to_copy, std::memory_order_relaxed);
        }

        if (current_packet_->bytes_played >= current_packet_->data.size())
        {
            // 回调只转移所有权；最终释放由播放器线程处理。
            if (!played_packets_.push(current_packet_))
            {
                break;
            }
            current_packet_.reset();
        }
    }

    // 起播和跳转后队列本来为空，只有播过数据之后取空才算欠载。
    const bool starved = bytes_to_fill > 0 && !decoder_finished_.load(std::memory_order_acquire);
    if (starved && (previous_buffer_full_ || bytes_to_fill < len))
    {
        underrun_count_.fetch_add(1, std::memory_order_relaxed);
    }
    previous_buffer_full_ = bytes_to_fill == 0;

    bool queue_empty = (packet_queue_.read_available() == 0) && (!current_packet_);

    if (!queue_empty || !bytes_to_fill || !decoder_finished_.load(std::memory_order_acquire)) return;
    if (continuation_)
    {
        auto& packet = *continuation_;
        const auto count = std::min<size_t>(bytes_to_fill, packet.data.size() - packet.bytes_played);
        apply_gain(stream_ptr, packet.data.data() + packet.bytes_played, count, volume * continuation_normalization_);
        packet.bytes_played += count;
        playback_drained_ = true;
    }
    else if (bytes_to_fill == len)
    {
        playback_drained_ = true;
    }
}

void audio_player::schedule_drain_check()
{
    if (!decoder_finished_ || !progress_timer_->isActive()) return;

    const qint64 bytes_per_second = pcm_bytes_per_second(audio_spec_);
    if (bytes_per_second == 0) return;
    const auto remaining_ms = approx_buffered_bytes_.load(std::memory_order_relaxed) * 1000 / bytes_per_second;
    const auto period_ms = audio_spec_.size * 1000LL / bytes_per_second;
    if (!continuation_requested_ && remaining_ms <= kProgressUpdateIntervalMs + 3 * period_ms)
    {
        continuation_requested_ = true;
        emit approaching_end(session_id_);
    }
    const auto delay = std::max<qint64>(kDrainCheckIntervalMs, remaining_ms);
    if (delay >= kProgressUpdateIntervalMs) return;
    if (!fast_drain_checks_.isValid()) fast_drain_checks_.start();
    const int interval = fast_drain_checks_.hasExpired(kFastDrainWindowMs) ? kProgressUpdateIntervalMs : static_cast<int>(delay);
    if (interval != progress_timer_->interval()) progress_timer_->setInterval(interval);
}

void audio_player::set_background(bool value)
{
    background_ = value;
    if (!value && progress_timer_->interval() > kProgressUpdateIntervalMs)
        progress_timer_->setInterval(kProgressUpdateIntervalMs);
}

void audio_player::update_progress_ui()
{
    if (!is_playing() || device_id_ == 0)
    {
        return;
    }

    played_packets_.consume_all([](const std::shared_ptr<audio_packet>&) {});
    if (playback_drained_)
    {
        on_playback_completed_internal();
        return;
    }

    const bool checking_drain = progress_timer_->interval() < kProgressUpdateIntervalMs;
    schedule_drain_check();
    if (checking_drain) return;

    if (!low_water_mark_triggered_.load(std::memory_order_relaxed) &&
        approx_buffered_bytes_.load(std::memory_order_relaxed) < buffer_low_water_mark_ &&
        packet_queue_.read_available() < kPacketCapacity / 4)
    {
        low_water_mark_triggered_.store(true, std::memory_order_relaxed);
        emit buffer_level_low(session_id_);
    }

    const qint64 bytes_per_second = pcm_bytes_per_second(audio_spec_);
    if (bytes_per_second == 0)
    {
        return;
    }

    qint64 buffer_latency_ms = (static_cast<qint64>(audio_spec_.size) * 1000) / bytes_per_second;

    qint64 processed_bytes = bytes_processed_by_device_.load();
    qint64 processed_ms = (processed_bytes * 1000) / bytes_per_second;
    qint64 current_playback_ms = playback_start_offset_ms_ + processed_ms - buffer_latency_ms;
    current_playback_ms = std::max<qint64>(current_playback_ms, 0);

    const int underruns = underrun_count_.load(std::memory_order_relaxed);
    if (underruns != reported_underruns_)
    {
        reported_underruns_ = underruns;
        LOG_WARN("播放缓冲欠载 session {} count {} position_ms {} buffered_bytes {}",
                 session_id_,
                 underruns,
                 current_playback_ms,
                 approx_buffered_bytes_.load(std::memory_order_relaxed));
    }

    LOG_TRACE("播放时钟 session {} start_offset_ms {} processed_ms {} latency_ms {} position_ms {}",
              session_id_,
              playback_start_offset_ms_,
              processed_ms,
              buffer_latency_ms,
              current_playback_ms);

    if (background_ && progress_timer_->interval() >= kProgressUpdateIntervalMs)
    {
        const auto buffered = approx_buffered_bytes_.load(std::memory_order_relaxed);
        const auto margin = bytes_per_second * kBackgroundPollMs / 1000;
        const bool steady = current_playback_ms >= 3 * kProgressUpdateIntervalMs &&
                            buffered >= buffer_low_water_mark_ + margin;
        const int interval = steady ? kBackgroundPollMs : kProgressUpdateIntervalMs;
        if (interval != progress_timer_->interval()) progress_timer_->setInterval(interval);
    }

    // 保留起播后的连续通知，下一首预加载依赖这些进度。
    if (background_ && last_notified_ms_ >= 3 * kProgressUpdateIntervalMs &&
        current_playback_ms >= last_notified_ms_ && current_playback_ms - last_notified_ms_ < kBackgroundProgressMs) return;
    last_notified_ms_ = current_playback_ms;
    emit progress_update(session_id_, current_playback_ms);
}
