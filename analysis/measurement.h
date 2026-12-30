#pragma once

#include <QHash>
#include <QStringList>
#include <functional>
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

struct measured_track
{
    qint64 id;
    QString path;
    QString album;
    qint64 duration_ms;
    recording_info info;
};

using recording_cache = QHash<QString, recording_info>;
using recording_groups = QList<QStringList>;

class normalization_index
{
public:
    void add(const QString& path, const QString& album, qint64 duration_ms, recording_info info);
    void remove(const QString& path);
    bool affects(normalization mode, const QString& current, const QString& changed) const;
    float gain(normalization mode, const QString& path) const;
    const recording_cache& tracks() const { return tracks_; }

private:
    using album_key = QPair<QString, QString>;
    struct summary
    {
        double energy = 0;
        double weight = 0;
        double peak = -70;
        QHash<QString, double> members;
    };
    recording_cache tracks_;
    QHash<QString, album_key> membership_;
    QHash<album_key, summary> albums_;
};

recording_groups match_recordings(const recording_cache& cache, const std::function<bool()>& cancelled = {});
