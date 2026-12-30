#ifndef SONG_DELEGATE_H
#define SONG_DELEGATE_H

#include <QIcon>
#include <QSet>
#include <QString>
#include <QStyledItemDelegate>

class QTreeView;
class QTreeWidget;
class QTreeWidgetItem;
struct Song;

// 标记正在播放的歌曲节点，由 song_delegate 绘制底色并加粗文字。
constexpr int kPlayingRole = Qt::UserRole + 1;
// 歌曲的搜索文本，见 song_search_text。
constexpr int kSearchTextRole = Qt::UserRole + 2;
// 歌手和专辑，为空时不显示。列表较窄时只在歌名之后显示歌手，足够宽时各占一列。
constexpr int kArtistRole = Qt::UserRole + 3;
constexpr int kAlbumRole = Qt::UserRole + 4;

class song_delegate final : public QStyledItemDelegate
{
   public:
    // 歌单列表和分组的音乐库中，歌曲是分组节点的子节点；不分组的音乐库每一行都是歌曲。
    // 按歌手或专辑分组时，组内不再重复显示分组标题已有的信息。
    enum class rows
    {
        nested_in_playlists,
        nested_in_artists,
        nested_in_albums,
        all_songs
    };

    explicit song_delegate(rows layout, QObject* parent = nullptr);
    void set_layout(rows layout) { layout_ = layout; }
    // 行高随视图宽度变化，而视图会缓存行高；在视图的 resizeEvent 中调用，变化时重新布局。
    void update_row_height(QTreeView* view);

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

   private:
    // 在 area 内画歌手；columns 为真时再加上专辑，各占一列。
    void paint_song_details(QPainter* painter, const QModelIndex& index, const QRect& area, int baseline, bool columns) const;

    rows layout_;
    int row_height_ = 0;
    QIcon collapsed_icon_;
    QIcon expanded_icon_;
};

// 分组节点左侧展开箭头占用的宽度，点击该区域展开或折叠。
constexpr int kGroupArrowWidth = 22;
// 分组内的歌曲相对分组标题的缩进。
constexpr int kNestedSongIndent = 12;
// 列表达到该宽度时，歌手和专辑各占一列。
constexpr int kSongColumnsWidth = 800;

// 按所有歌曲中最长的时长文本设置时长列宽。
void update_duration_column_width(QTreeWidget* tree);
// 只有部分歌曲的时长改变时使用，removed 和 added 为改变前后的时长文本；通常不必遍历所有歌曲。
void update_duration_column_width(QTreeWidget* tree, const QSet<QString>& removed, const QSet<QString>& added);
// 填写歌曲节点首列的歌名、歌手、专辑和搜索文本。
void set_song_item_text(QTreeWidgetItem* item, const Song& song);
// 歌曲节点是否匹配搜索关键字，空关键字匹配所有歌曲。
bool song_item_matches(const QTreeWidgetItem* item, const QString& keyword);
// 未知时长显示为 --:--。
QString format_duration_ms(qint64 duration_ms);
// 播放位置与时长格式相同，开头显示为 0:00。
QString format_position_ms(qint64 position_ms);

#endif
