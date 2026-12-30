#ifndef SONG_TEXT_H
#define SONG_TEXT_H

#include <QCollator>
#include <QList>
#include <QString>
#include <QStringList>
#include "playlist_data.h"

// 歌曲列表显示用的文本：还原常见 HTML 实体并去除首尾空白。
QString normalize_display_text(const QString& text);
// 列表中显示的歌名：优先用标签标题，没有时用去掉扩展名的文件名。
QString song_display_title(const Song& song);
QString song_display_artist(const Song& song);
QString song_display_album(const Song& song);
class song_text_fields
{
   public:
    song_text_fields() = default;
    explicit song_text_fields(const Song& song);
    QString search_text() const;
    Song unpack(const QString& path, qint64 duration_ms) const;

   private:
    QString fields_;
    qsizetype title_start_ = 0;
    qsizetype artist_start_ = 0;
    qsizetype album_start_ = 0;
};

// 搜索时匹配的文本，包含文件名、标题、歌手和专辑。
QString song_search_text(const Song& song);
// 完整路径以及已有的标题、歌手、专辑，每项一行。
QStringList song_tooltip_lines(const Song& song);
// 按显示的歌名、歌手、文件名自然排序（不分大小写），返回排序后各位置对应的原下标。
QList<qsizetype> sorted_song_order(const QList<Song>& songs);

struct song_sort_key
{
    QString title;
    QString artist;
    QString file_name;

    int compare(const song_sort_key& other, const QCollator& collator) const;
};
#endif
