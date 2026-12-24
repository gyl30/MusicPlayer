#ifndef SONG_DELEGATE_H
#define SONG_DELEGATE_H

#include <QIcon>
#include <QStyledItemDelegate>

class QTreeWidget;
class QTreeWidgetItem;
struct Song;

// 标记正在播放的歌曲节点，由 song_delegate 绘制底色和左侧竖条。
constexpr int kPlayingRole = Qt::UserRole + 1;
// 歌曲的搜索文本，见 song_search_text。
constexpr int kSearchTextRole = Qt::UserRole + 2;
// 画在歌名之后的歌手，为空时不显示。
constexpr int kArtistRole = Qt::UserRole + 3;

class song_delegate final : public QStyledItemDelegate
{
   public:
    // 歌单列表和分组的音乐库中，歌曲是分组节点的子节点；不分组的音乐库每一行都是歌曲。
    enum class rows
    {
        nested_in_playlists,
        all_songs
    };

    explicit song_delegate(rows layout, QObject* parent = nullptr);
    void set_layout(rows layout) { layout_ = layout; }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

   private:
    rows layout_;
    QIcon collapsed_icon_;
    QIcon expanded_icon_;
};

// 分组节点左侧展开箭头占用的宽度，点击该区域展开或折叠。
constexpr int kGroupArrowWidth = 22;

// 按所有歌曲中最长的时长文本设置时长列宽。
void update_duration_column_width(QTreeWidget* tree);
// 填写歌曲节点首列的歌名、歌手和搜索文本。
void set_song_item_text(QTreeWidgetItem* item, const Song& song);
// 歌曲节点是否匹配搜索关键字，空关键字匹配所有歌曲。
bool song_item_matches(const QTreeWidgetItem* item, const QString& keyword);
// 未知时长显示为 --:--。
QString format_duration_ms(qint64 duration_ms);
// 播放位置与时长格式相同，开头显示为 0:00。
QString format_position_ms(qint64 position_ms);

#endif
