#include <QSet>
#include <QStringMatcher>
#include <QTreeWidget>

#include "playlist_filter.h"
#include "playlist_song_item.h"
#include "song_delegate.h"

// 用同一个关键字匹配大量歌曲。QStringMatcher 省去每首歌的准备工作，但只有一个字符时不如直接查找。
class keyword_matcher
{
   public:
    explicit keyword_matcher(const QString& keyword) : keyword_(keyword), matcher_(keyword, Qt::CaseInsensitive) {}

    bool matches(const playlist_song_item& song) const
    {
        const QString& text = song.search_text();
        return keyword_.size() == 1 ? text.contains(keyword_.front(), Qt::CaseInsensitive) : matcher_.indexIn(text) >= 0;
    }

   private:
    QString keyword_;
    QStringMatcher matcher_;
};

static qint64 playlist_id(const QTreeWidgetItem* playlist) { return playlist->data(0, Qt::UserRole).toLongLong(); }

static void set_song_visible(QTreeWidget* tree, QBitArray& hidden, int row, const QModelIndex& parent, bool visible)
{
    if (hidden.testBit(row) != visible) return;
    tree->setRowHidden(row, parent, !visible);
    hidden.setBit(row, !visible);
}

// setHidden 会让视图推迟布局。多张歌单接连展开时，先调用它可以合并成一次布局。
static void set_playlist_state(QTreeWidgetItem* playlist, bool visible, bool expanded)
{
    if (playlist->isHidden() == visible || playlist->isExpanded() != expanded) playlist->setHidden(!visible);
    playlist->setExpanded(expanded);
}

void playlist_filter::apply(const QString& keyword)
{
    const recheck scope = recheck_for(keyword);
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* playlist = tree_->topLevelItem(i);
        const qint64 id = playlist_id(playlist);
        if (keyword.isEmpty())
        {
            if (!keyword_.isEmpty()) show_all_songs(playlist);
            set_playlist_state(playlist, true, expansion_before_.value(id, playlist->isExpanded()));
            continue;
        }
        if (!expansion_before_.contains(id)) expansion_before_.insert(id, playlist->isExpanded());
        const bool any_match = filter_songs(playlist, keyword, scope);
        set_playlist_state(playlist, any_match, any_match);
    }
    if (keyword.isEmpty())
    {
        expansion_before_.clear();
        hidden_songs_.clear();
    }
    keyword_ = keyword;
}

playlist_filter::recheck playlist_filter::recheck_for(const QString& keyword) const
{
    // 关键字变长后，已隐藏的歌曲不可能重新匹配；变短后，仍显示的歌曲必然匹配。
    // 关键字不变时用于重建过的歌单，新节点都还没有隐藏。
    if (keyword.contains(keyword_, Qt::CaseInsensitive)) return recheck::visible;
    if (keyword_.contains(keyword, Qt::CaseInsensitive)) return recheck::hidden;
    return recheck::all;
}

QBitArray& playlist_filter::hidden_songs(QTreeWidgetItem* playlist)
{
    QBitArray& hidden = hidden_songs_[playlist_id(playlist)];
    if (hidden.size() != playlist->childCount()) hidden.resize(playlist->childCount());
    return hidden;
}

bool playlist_filter::filter_songs(QTreeWidgetItem* playlist, const QString& keyword, recheck scope)
{
    const keyword_matcher matcher(keyword);
    const QModelIndex parent = tree_->indexFromItem(playlist);
    QBitArray& hidden = hidden_songs(playlist);
    bool any_match = false;
    for (int i = 0; i < playlist->childCount(); ++i)
    {
        const bool visible = !hidden.testBit(i);
        if (scope == (visible ? recheck::hidden : recheck::visible))
        {
            any_match = any_match || visible;
            continue;
        }
        const auto* song = playlist_song_item::from(playlist->child(i));
        if (song == nullptr) continue;
        const bool match = matcher.matches(*song);
        set_song_visible(tree_, hidden, i, parent, match);
        any_match = any_match || match;
    }
    return any_match;
}

void playlist_filter::show_all_songs(QTreeWidgetItem* playlist)
{
    const QModelIndex parent = tree_->indexFromItem(playlist);
    QBitArray& hidden = hidden_songs(playlist);
    for (int i = 0; i < playlist->childCount(); ++i) set_song_visible(tree_, hidden, i, parent, true);
}

void playlist_filter::update_tags(const QMap<QString, scanned_song>& results)
{
    // 每首歌都要查一次，哈希表比 QMap 逐级比较路径快。
    QHash<QString, const scanned_song*> tags_by_path;
    tags_by_path.reserve(results.size());
    for (auto it = results.cbegin(); it != results.cend(); ++it) tags_by_path.insert(it.key(), &it.value());

    QSet<QString> old_durations;
    QSet<QString> new_durations;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* playlist = tree_->topLevelItem(i);
        QList<int> changed;
        for (int j = 0; j < playlist->childCount(); ++j)
        {
            auto* song = playlist_song_item::from(playlist->child(j));
            const auto* tags = song != nullptr ? tags_by_path.value(song->path()) : nullptr;
            if (tags == nullptr) continue;
            old_durations.insert(song->text(1));
            song->update_tags(*tags);
            new_durations.insert(song->text(1));
            changed.append(j);
        }
        if (!changed.isEmpty()) refilter_songs(playlist, changed);
    }
    update_duration_column_width(tree_, old_durations, new_durations);
}

// 更新标签会发出信号，所以等一张歌单更新完再读取关键字和隐藏状态。
void playlist_filter::refilter_songs(QTreeWidgetItem* playlist, const QList<int>& rows)
{
    if (keyword_.isEmpty()) return;
    const keyword_matcher matcher(keyword_);
    const QModelIndex parent = tree_->indexFromItem(playlist);
    QBitArray& hidden = hidden_songs(playlist);
    for (const int row : rows)
    {
        if (const auto* song = playlist_song_item::from(playlist->child(row))) set_song_visible(tree_, hidden, row, parent, matcher.matches(*song));
    }
    const bool any_match = hidden.count(false) > 0;
    if (playlist->isHidden() != any_match) return;
    // 只展开新出现匹配的歌单，不改动过滤期间手动折叠的歌单。
    playlist->setHidden(!any_match);
    if (any_match) playlist->setExpanded(true);
}
