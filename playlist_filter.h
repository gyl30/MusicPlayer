#ifndef PLAYLIST_FILTER_H
#define PLAYLIST_FILTER_H

#include <QBitArray>
#include <QHash>
#include <QList>
#include <QMap>
#include <QString>

#include "playlist_data.h"

class QTreeWidget;
class QTreeWidgetItem;

// 按关键字隐藏歌单列表中的歌曲，没有匹配歌曲的歌单一并隐藏。
// QTreeView 为每个隐藏行保存一个持久索引，逐行读写都很慢，所以只在行的可见性改变时才通知视图。
class playlist_filter
{
   public:
    explicit playlist_filter(QTreeWidget* tree) : tree_(tree) {}

    // 关键字改变，或者歌单增加、重建之后调用。首次过滤时记下各歌单的展开状态，关键字清空后恢复。
    void apply(const QString& keyword);
    // 歌单的歌曲节点全部重建后，在 apply 之前调用；新节点都还没有隐藏。
    void songs_rebuilt(qint64 playlist_id) { hidden_songs_.remove(playlist_id); }
    // 刷新歌曲的标签和时长，并让新标签立即参与过滤。
    void update_tags(const QMap<QString, scanned_song>& results);

   private:
    // 需要重新匹配的歌曲，其余歌曲保持原来的可见性。
    enum class recheck
    {
        visible,
        hidden,
        all
    };
    [[nodiscard]] recheck recheck_for(const QString& keyword) const;
    // 歌单中各行是否被搜索隐藏，与视图中的隐藏状态同步更新。
    QBitArray& hidden_songs(QTreeWidgetItem* playlist);
    // 返回歌单中是否有匹配的歌曲。
    bool filter_songs(QTreeWidgetItem* playlist, const QString& keyword, recheck scope);
    void show_all_songs(QTreeWidgetItem* playlist);
    // 标签改变后重新匹配这些行，并更新歌单的可见性。
    void refilter_songs(QTreeWidgetItem* playlist, const QList<int>& rows);

    QTreeWidget* tree_;
    QHash<qint64, QBitArray> hidden_songs_;
    // 当前各行可见性所依据的关键字，没有过滤时为空。
    QString keyword_;
    // 开始过滤前各歌单的展开状态。
    QHash<qint64, bool> expansion_before_;
};

#endif
