#ifndef PLAYLIST_SONG_ITEM_H
#define PLAYLIST_SONG_ITEM_H

#include <QList>
#include <QTreeWidgetItem>

#include "playlist_data.h"

// 歌单中的一首歌。搜索和量宽会访问每一行，标题、歌手、专辑和提示只为实际显示的行生成。
class playlist_song_item final : public QTreeWidgetItem
{
   public:
    // 按顺序创建一批节点，由调用方加入歌单。
    static QList<QTreeWidgetItem*> create(const QList<Song>& songs);
    // 不是歌曲节点时返回空指针。
    static playlist_song_item* from(QTreeWidgetItem* item);

    const QString& path() const { return song_.file_path; }
    const QString& search_text() const { return search_; }
    void update_tags(const scanned_song& tags);

    QVariant data(int column, int role) const override;
    void setData(int column, int role, const QVariant& value) override;

   private:
    explicit playlist_song_item(const Song& song);

    static constexpr int kType = QTreeWidgetItem::UserType + 1;

    Song song_;
    QString search_;
};

#endif
