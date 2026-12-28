#pragma once

#include <QHash>
#include <QStringList>
#include <optional>

enum class normalization { off, track, album };

struct recording_info
{
    qint64 bytes = 0;
    qint64 modified = 0;
    double loudness = -70;
    double peak = -120;
    double range = 0;
    double high = -91;
    int bitrate = 0;
    bool errors = false;
    QByteArray hash;
    QByteArray fingerprint;

    bool current(const QString& path) const;
    static std::optional<recording_info> parse(const QByteArray& log, const QByteArray& fp);
};

using recording_cache = QHash<QString, recording_info>;
using recording_groups = QList<QStringList>;

struct Song;
float playback_gain(normalization mode, const QString& path, const QList<Song>& songs, const recording_cache& cache);
recording_groups match_recordings(const recording_cache& cache);
