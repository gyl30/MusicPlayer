#ifndef SONG_DELEGATE_H
#define SONG_DELEGATE_H

#include <QIcon>
#include <QStyledItemDelegate>

class QTreeWidget;

// 标记正在播放的歌曲节点，由 song_delegate 绘制底色和左侧竖条。
constexpr int kPlayingRole = Qt::UserRole + 1;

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
// 歌曲列表显示用的文本：还原常见 HTML 实体并去除首尾空白。
QString normalize_display_text(const QString& text);
// 未知时长显示为 --:--。
QString format_duration_ms(qint64 duration_ms);

#endif
