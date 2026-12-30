#include <QApplication>
#include <QPainter>
#include <QSet>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QWidget>
#include <utility>

#include "app_theme.h"
#include "song_delegate.h"
#include "song_text.h"
#include "themed_icon.h"

// 歌名与歌手之间的间距。
constexpr int kArtistSpacing = 10;

// 各主题下列表行的颜色和形状。
struct row_style
{
    const char* accent;
    const char* primary;
    const char* secondary;
    // 选中行的文字颜色，为空时与未选中时相同。
    const char* selected_text;
    const char* playing;
    const char* playing_selected;
    const char* selected;
    const char* hovered;
    // 隔行底色，为空时各行相同。
    const char* striped;
    // 行色块距列表左右边缘的距离和圆角；圆角为 0 时铺满整行。
    int inset;
    int radius;
};

static const row_style& current_row_style()
{
    static constexpr row_style kLight{"#0D5DBC", "#1D1F23", "#5B616B", nullptr, "#E3EEFC", "#CFE2FA", "#E6E8EC", "#EFF0F3", nullptr, 4, 8};
    static constexpr row_style kDark{"#8CC3FF", "#F1F2F4", "#AEB3BB", nullptr, "#1E3348", "#25425F", "#2F3238", "#25272B", nullptr, 4, 8};
    static constexpr row_style kXp{"#0B4FCE", "#000000", "#4D4D4D", "#FFFFFF", "#DCE8FB", "#1E4FA0", "#316AC5", "#EFF3FB", nullptr, 0, 0};
    static constexpr row_style kMac{"#1450A8", "#000000", "#4D4D4D", "#FFFFFF", "#CFE3FA", "#1C4F9E", "#2F6FCC", "#E3ECF7", "#F1F5FA", 0, 0};
    switch (current_theme())
    {
        case app_theme::dark: return kDark;
        case app_theme::xp: return kXp;
        case app_theme::mac: return kMac;
        default: return kLight;
    }
}
// 分列显示时，列与列之间的间距。
constexpr int kColumnSpacing = 16;

song_delegate::song_delegate(rows layout, QObject* parent)
    : QStyledItemDelegate(parent),
      layout_(layout),
      collapsed_icon_(themed_icon(":/icons/chevron-right.svg")),
      expanded_icon_(themed_icon(":/icons/chevron-down.svg"))
{
}

static int row_height(const QWidget* view) { return view != nullptr && view->width() >= 460 ? 40 : 34; }

QSize song_delegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& /*index*/) const { return QSize(80, row_height(option.widget)); }

void song_delegate::update_row_height(QTreeView* view)
{
    const int height = row_height(view);
    if (height == row_height_) return;
    row_height_ = height;
    view->doItemsLayout();
}

void song_delegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    painter->save();
    const row_style& style = current_row_style();
    const bool song = layout_ == rows::all_songs || index.parent().isValid();
    const bool first_column = index.column() == 0;
    const bool playing = song && index.siblingAtColumn(0).data(kPlayingRole).toBool();
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;
    const auto text_color = [&](const char* color) { return QColor(selected && style.selected_text != nullptr ? style.selected_text : color); };

    // 整行画成一个圆角色块，每一列只画落在自己范围内的部分；首列连同左侧缩进区一起绘制。
    QRect row = option.rect;
    if (first_column) row.setLeft(0);
    const auto* view = qobject_cast<const QTreeWidget*>(option.widget);
    const int row_width = view != nullptr ? view->viewport()->width() : row.right() + 1;
    // 不用 setAllColumnsShowFocus：Fusion 会在整行上叠加自己的渐变和边框。
    const bool current = view != nullptr && view->hasFocus() && view->currentIndex().siblingAtColumn(index.column()) == index;
    // 选中的行已有底色，只在用键盘操作时再加焦点框。
    const bool focus_ring = current && (!selected || (option.state & QStyle::State_KeyboardFocusChange));
    const bool striped = song && style.striped != nullptr && index.row() % 2 != 0;
    if (selected || playing || hovered || striped || focus_ring)
    {
        QColor fill(Qt::transparent);
        if (playing)
            fill = QColor(selected ? style.playing_selected : style.playing);
        else if (selected)
            fill = QColor(style.selected);
        else if (hovered)
            fill = QColor(style.hovered);
        else if (striped)
            fill = QColor(style.striped);
        painter->setClipRect(row);
        painter->setPen(focus_ring ? QPen(text_color(style.accent)) : QPen(Qt::NoPen));
        if (style.radius == 0)
        {
            // 方形色块铺满整行，相邻的行之间不留缝。
            painter->fillRect(row, fill);
            if (focus_ring) painter->drawRect(0, row.top(), row_width - 1, row.height() - 1);
        }
        else
        {
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setBrush(fill);
            painter->drawRoundedRect(QRectF(style.inset + 0.5, row.top() + 1.5, row_width - 2 * style.inset - 1, row.height() - 3), style.radius, style.radius);
        }
        painter->setClipping(false);
    }

    QRect text = option.rect.adjusted(4, 0, -12, 0);
    if (first_column) text.setLeft(layout_ == rows::all_songs ? 10 : song ? kGroupArrowWidth + kNestedSongIndent : kGroupArrowWidth);
    const bool columns = song && first_column && option.widget != nullptr && option.widget->width() >= kSongColumnsWidth;
    // 分列时歌名占一半宽度，其余由歌手和专辑平分。
    const int title_width = columns ? text.width() / 2 - kColumnSpacing : text.width();
    if (first_column && !song && index.model()->hasChildren(index))
    {
        QRect arrow(0, 0, 18, 18);
        arrow.moveCenter(QRect(0, row.top(), kGroupArrowWidth, row.height()).center());
        (option.state & QStyle::State_Open ? expanded_icon_ : collapsed_icon_).paint(painter, arrow, Qt::AlignCenter, selected ? QIcon::Selected : QIcon::Normal);
    }

    QFont font = option.font;
    font.setPointSize(option.widget != nullptr && option.widget->width() >= 460 ? 11 : 10);
    const QFontMetrics regular(font);
    // 按垂直居中绘制时，中文后备字体会改变行高，时长与歌名会错开；改为整行共用由主字体决定的基线。
    const int baseline = text.top() + (text.height() - regular.height()) / 2 + regular.ascent();
    const QColor secondary = text_color(style.secondary);
    QFont main_font = font;
    main_font.setBold(playing || !song);
    const QFontMetrics metrics(main_font);
    const QString main_text = metrics.elidedText(index.data().toString(), Qt::ElideRight, title_width);
    const int main_width = metrics.horizontalAdvance(main_text);
    painter->setFont(main_font);
    painter->setPen(playing ? text_color(style.accent) : song && first_column ? text_color(style.primary) : secondary);
    painter->drawText(first_column ? text.left() : text.left() + text.width() - main_width, baseline, main_text);

    if (song && first_column)
    {
        painter->setFont(font);
        painter->setPen(secondary);
        const int details_left = columns ? text.width() / 2 : main_width + kArtistSpacing;
        paint_song_details(painter, index, text.adjusted(details_left, 0, 0, 0), baseline, columns);
    }
    painter->restore();
}

void song_delegate::paint_song_details(QPainter* painter, const QModelIndex& index, const QRect& area, int baseline, bool columns) const
{
    QList<int> roles;
    if (layout_ != rows::nested_in_artists) roles.append(kArtistRole);
    if (columns && layout_ != rows::nested_in_albums) roles.append(kAlbumRole);
    if (roles.isEmpty()) return;
    const QFontMetrics metrics(painter->font());
    const int column_width = area.width() / static_cast<int>(roles.size());
    for (int i = 0; i < roles.size(); ++i)
    {
        const QString detail = index.data(roles[i]).toString();
        const bool last = i + 1 == roles.size();
        const QString shown = metrics.elidedText(detail, Qt::ElideRight, last ? column_width : column_width - kColumnSpacing);
        // 连一个字都放不下时不显示。
        if (shown.size() > 1 || shown == detail) painter->drawText(area.left() + i * column_width, baseline, shown);
    }
}

// 显示这些时长文本所需的列宽。
static int duration_column_width(const QTreeWidget* tree, const QSet<QString>& durations)
{
    QFont duration_font = tree->font();
    duration_font.setPointSize(11);
    duration_font.setBold(true);
    const QFontMetrics metrics(duration_font);
    int text_width = metrics.horizontalAdvance(QStringLiteral("--:--"));
    for (const auto& text : durations)
    {
        text_width = qMax(text_width, metrics.horizontalAdvance(text));
    }
    return qMax(text_width + 24, 64);
}

void update_duration_column_width(QTreeWidget* tree)
{
    QSet<QString> durations;
    for (QTreeWidgetItemIterator it(tree); *it != nullptr; ++it)
    {
        durations.insert((*it)->text(1));
    }
    tree->setColumnWidth(1, duration_column_width(tree, durations));
}

void update_duration_column_width(QTreeWidget* tree, const QSet<QString>& removed, const QSet<QString>& added)
{
    const int current = tree->columnWidth(1);
    const int required = duration_column_width(tree, added);
    if (required >= current)
    {
        tree->setColumnWidth(1, required);
    }
    else if (duration_column_width(tree, removed) >= current)
    {
        // 原来最长的时长可能已经没有了，只能重新找出最长的。
        update_duration_column_width(tree);
    }
}

void set_song_item_text(QTreeWidgetItem* item, const Song& song)
{
    item->setText(0, song_display_title(song));
    item->setData(0, kArtistRole, song_display_artist(song));
    item->setData(0, kAlbumRole, song_display_album(song));
    item->setData(0, kSearchTextRole, song_search_text(song));
}

bool song_item_matches(const QTreeWidgetItem* item, const QString& keyword)
{
    return keyword.isEmpty() || item->data(0, kSearchTextRole).toString().contains(keyword, Qt::CaseInsensitive);
}

QString format_duration_ms(qint64 duration_ms)
{
    if (duration_ms <= 0)
    {
        return QStringLiteral("--:--");
    }
    return format_position_ms(duration_ms);
}

QString format_position_ms(qint64 position_ms)
{
    const qint64 total_seconds = qMax<qint64>(0, position_ms) / 1000;
    const qint64 hours = total_seconds / 3600;
    const qint64 minutes = (total_seconds % 3600) / 60;
    const qint64 seconds = total_seconds % 60;
    if (hours > 0)
    {
        return QString("%1:%2:%3").arg(hours).arg(minutes, 2, 10, QLatin1Char('0')).arg(seconds, 2, 10, QLatin1Char('0'));
    }

    return QString("%1:%2").arg(minutes).arg(seconds, 2, 10, QLatin1Char('0'));
}
