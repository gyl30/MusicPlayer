#ifndef AUDIO_PACKET
#define AUDIO_PACKET

#include <cstdint>
#include <vector>
#include <QMetaType>
#include <QString>
#include <QList>

struct audio_packet
{
    int64_t ms;
    std::vector<uint8_t> data;
    size_t bytes_played = 0;
};

struct LyricCue
{
    qint64 ms;
    qsizetype offset;
};

struct LyricLine
{
    qint64 timestamp_ms;
    QString text;
    QList<LyricCue> cues{};
    qint64 clipped_ms = 0;  // 正 offset 使行首早于零的部分。
};

Q_DECLARE_METATYPE(std::shared_ptr<audio_packet>);
Q_DECLARE_METATYPE(QList<LyricLine>);

#endif
