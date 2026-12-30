#include <QFileInfo>

#include "song_scanner.h"
#include "log.h"
#include "scoped_exit.h"
#include "tag_text.h"
#include "ffmpeg_error.h"
#include "wav_probe.h"

extern "C"
{
#include <libavformat/avformat.h>
}

constexpr int kScanBatchSize = 64;

song_scanner::song_scanner(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<QMap<QString, scanned_song>>("QMap<QString,scanned_song>");
    worker_ = std::thread(&song_scanner::scan_loop, this);
}

song_scanner::~song_scanner() { shutdown(); }

void song_scanner::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
    }
    ready_.notify_all();
    if (worker_.joinable())
    {
        worker_.join();
    }
}

song_scanner::file_state song_scanner::state_of(const QString& path)
{
    const QFileInfo info(path);
    if (!info.exists()) return {};
    return {info.size(), info.lastModified()};
}

void song_scanner::enqueue(const QStringList& paths)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& path : paths)
        {
            auto active = scheduled_.find(path);
            if (active != scheduled_.end())
            {
                if (active->second == scan_state::invalidated) active->second = scan_state::retry;
                continue;
            }
            const auto failed = failed_.constFind(path);
            if (failed != failed_.constEnd())
            {
                if (*failed == state_of(path)) continue;
                failed_.erase(failed);
            }
            scheduled_.emplace(path, scan_state::scheduled);
            pending_.push_back(path);
        }
    }
    ready_.notify_one();
}

void song_scanner::invalidate(const QStringList& paths)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& path : paths)
    {
        auto active = scheduled_.find(path);
        if (active != scheduled_.end()) active->second = scan_state::invalidated;
        failed_.remove(path);
    }
}

void song_scanner::filter_invalidated(QMap<QString, scanned_song>& results)
{
    std::lock_guard<std::mutex> lock(mutex_);
    results.removeIf([this](auto it) { return scheduled_.at(it.key()) != scan_state::scheduled; });
}

void song_scanner::acknowledge(const QStringList& paths)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& path : paths)
    {
        if (scheduled_.at(path) == scan_state::retry)
        {
            scheduled_[path] = scan_state::scheduled;
            pending_.push_back(path);
        }
        else scheduled_.erase(path);
    }
    awaiting_commit_ = false;
    ready_.notify_one();
}

int song_scanner::interrupt(void* context)
{
    return static_cast<song_scanner*>(context)->stopped_.load() ? 1 : 0;
}

// 容器标签优先；Ogg/Opus 等格式的标签保存在音频流上。
static QString read_tag(const AVFormatContext* context, const AVStream* stream, const char* key)
{
    const AVDictionaryEntry* entry = av_dict_get(context->metadata, key, nullptr, 0);
    if (entry == nullptr && stream != nullptr)
    {
        entry = av_dict_get(stream->metadata, key, nullptr, 0);
    }
    return entry != nullptr ? decode_tag_text(entry->value, context->iformat->name).trimmed() : QString();
}

scanned_song song_scanner::scan(const QString& path)
{
    scanned_song result;
    AVFormatContext* context = avformat_alloc_context();
    if (context == nullptr)
    {
        return result;
    }
    DEFER(avformat_close_input(&context));
    context->interrupt_callback = {interrupt, this};
    int ret = avformat_open_input(&context, path.toUtf8().constData(), nullptr, nullptr);
    if (ret < 0)
    {
        LOG_WARN("读取歌曲信息失败 file {} error {}", path.toStdString(), ffmpeg_error_string(ret));
        return result;
    }
    ret = find_audio_stream_info(context, path);
    if (ret < 0)
    {
        LOG_WARN("读取歌曲流信息失败 file {} error {}", path.toStdString(), ffmpeg_error_string(ret));
    }
    const int index = av_find_best_stream(context, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    const AVStream* stream = index >= 0 ? context->streams[index] : nullptr;
    result.title = read_tag(context, stream, "title");
    result.artist = read_tag(context, stream, "artist");
    result.album = read_tag(context, stream, "album");
    result.duration_ms = 0;
    if (context->duration != AV_NOPTS_VALUE && context->duration > 0)
    {
        result.duration_ms = context->duration / (AV_TIME_BASE / 1000);
    }
    else if (stream != nullptr && stream->duration != AV_NOPTS_VALUE && stream->duration > 0)
    {
        result.duration_ms = av_rescale_q(stream->duration, stream->time_base, {1, 1000});
    }
    return result;
}

void song_scanner::scan_loop()
{
    while (!stopped_)
    {
        QStringList batch;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [this] { return stopped_ || !pending_.empty(); });
            if (stopped_)
            {
                return;
            }
            while (!pending_.empty() && batch.size() < kScanBatchSize)
            {
                batch.append(pending_.front());
                pending_.pop_front();
            }
        }
        QMap<QString, scanned_song> results;
        for (const auto& path : batch)
        {
            if (stopped_)
            {
                return;
            }
            const file_state before = state_of(path);
            const scanned_song song = scan(path);
            if (song.duration_ms == kSongScanFailed)
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (scheduled_.at(path) == scan_state::scheduled) failed_.insert(path, before);
            }
            results.insert(path, song);
        }
        // 探测下一批可与写库并行，但同步编辑最多只需等待一个扫描事务。
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [this] { return stopped_ || !awaiting_commit_; });
            if (stopped_) return;
            awaiting_commit_ = true;
        }
        emit songs_scanned(results);
    }
}
