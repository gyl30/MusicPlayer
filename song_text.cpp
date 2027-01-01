#include <QCollator>
#include <QStringBuilder>
#include <QFileInfo>
#include <algorithm>
#include <numeric>

#include "song_text.h"

QString normalize_display_text(const QString& text)
{
    QString display_text = text.trimmed().normalized(QString::NormalizationForm_C);
    if (!display_text.contains(QLatin1Char('&'))) return display_text;
    display_text.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    display_text.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    display_text.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    display_text.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    return display_text;
}

QString song_display_title(const Song& song)
{
    // 标签中可能有换行，列表只显示一行。
    const QString title = normalize_display_text(song.title).simplified();
    if (!title.isEmpty()) return title;
    const QString base_name = normalize_display_text(QFileInfo(song.file_name).completeBaseName());
    return base_name.isEmpty() ? song.file_name : base_name;
}

QString song_display_artist(const Song& song) { return normalize_display_text(song.artist).simplified(); }

QString song_display_album(const Song& song) { return normalize_display_text(song.album).simplified(); }

song_text_fields::song_text_fields(const Song& song)
{
    constexpr QLatin1Char newline('\n');
    fields_ = song.file_name % newline % song.title % newline % song.artist % newline % song.album;
    title_start_ = song.file_name.size() + 1;
    artist_start_ = title_start_ + song.title.size() + 1;
    album_start_ = artist_start_ + song.artist.size() + 1;
}

QString song_text_fields::search_text() const { return normalize_display_text(fields_); }

Song song_text_fields::unpack(const QString& path, qint64 duration_ms) const
{
    return {path, fields_.left(title_start_ - 1), duration_ms, fields_.mid(title_start_, artist_start_ - title_start_ - 1),
            fields_.mid(artist_start_, album_start_ - artist_start_ - 1), fields_.mid(album_start_)};
}

QString song_search_text(const Song& song) { return song_text_fields(song).search_text(); }

QStringList song_tooltip_lines(const Song& song)
{
    QStringList lines{song.file_path};
    if (!song.title.isEmpty()) lines.append(QString("标题：%1").arg(song.title));
    if (!song.artist.isEmpty()) lines.append(QString("歌手：%1").arg(song.artist));
    if (!song.album.isEmpty()) lines.append(QString("专辑：%1").arg(song.album));
    return lines;
}

int song_sort_key::compare(const song_sort_key& other, const QCollator& collator) const
{
    if (const int result = collator.compare(title, other.title)) return result;
    if (const int result = collator.compare(artist, other.artist)) return result;
    return collator.compare(file_name, other.file_name);
}

QList<qsizetype> sorted_song_order(const QList<Song>& songs)
{
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    QList<song_sort_key> keys;
    keys.reserve(songs.size());
    for (const auto& song : songs)
        keys.append({song_display_title(song), song_display_artist(song), song.file_name});

    QList<qsizetype> order(songs.size());
    std::iota(order.begin(), order.end(), qsizetype{0});
    std::sort(order.begin(), order.end(), [&](qsizetype left, qsizetype right)
    {
        if (const int result = keys.at(left).compare(keys.at(right), collator)) return result < 0;
        return left < right;
    });
    return order;
}
