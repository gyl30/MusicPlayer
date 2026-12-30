#ifndef WAV_PROBE_H
#define WAV_PROBE_H

#include <QCache>
#include <QCryptographicHash>
#include <QFileInfo>
#include <algorithm>
#include <mutex>

extern "C"
{
#include <libavformat/avformat.h>
}

inline int find_audio_stream_info(AVFormatContext* context, const QString& path)
{
    const auto probe = [&] { return avformat_find_stream_info(context, nullptr); };
    if (qstrcmp(context->iformat->name, "wav") != 0 || context->nb_streams != 1) return probe();

    const AVStream* stream = context->streams[0];
    const auto* codec = stream->codecpar;
    const int channels = codec->ch_layout.nb_channels;
    AVIOContext* io = context->pb;
    if (codec->codec_id != AV_CODEC_ID_PCM_S16LE || (channels != 1 && channels != 2) ||
        codec->block_align != 2 * channels || codec->sample_rate <= 0 || stream->duration <= 0 ||
        !io || io->error || !(io->seekable & AVIO_SEEKABLE_NORMAL)) return probe();

    // DTS 也可能使用 PCM 文件头。仅当上次完整探测读到的内容一致时才缩短探测。
    const auto start = avio_tell(io);
    const QFileInfo file(path);
    constexpr int probe_limit = 16 * 1024;
    const int prefix_size = static_cast<int>(std::min<qint64>(file.size(), 1024 * 1024));
    if (!file.isFile() || start < 0 || start >= prefix_size - probe_limit ||
        stream->duration > (file.size() - start) / codec->block_align) return probe();

    QByteArray prefix(prefix_size, Qt::Uninitialized);
    if (avio_seek(io, 0, SEEK_SET) < 0) return probe();
    const int bytes = avio_read(io, reinterpret_cast<unsigned char*>(prefix.data()), prefix_size);
    if (avio_seek(io, start, SEEK_SET) != start) return AVERROR(EIO);
    if (bytes != prefix_size || io->error) return probe();

    const auto digest = QCryptographicHash::hash(prefix, QCryptographicHash::Blake2b_256);
    if (digest.isEmpty()) return probe();

    static QCache<QString, QByteArray> known_pcm(512);
    static std::mutex mutex;
    bool known = false;
    {
        std::lock_guard lock(mutex);
        const auto* previous = known_pcm.object(path);
        known = previous && *previous == digest;
    }

    const auto before = io->bytes_read;
    const auto limit = context->probesize;
    if (known) context->probesize = std::min<int64_t>(limit, probe_limit);
    const int result = probe();
    context->probesize = limit;

    const auto end = avio_tell(io);
    if (!known && result >= 0 && !io->error && io->bytes_read - before <= prefix_size - start &&
        end > start && end <= prefix_size && context->streams[0]->codecpar->codec_id == AV_CODEC_ID_PCM_S16LE)
    {
        std::lock_guard lock(mutex);
        known_pcm.insert(path, new QByteArray(digest));
    }
    return result;
}

#endif
