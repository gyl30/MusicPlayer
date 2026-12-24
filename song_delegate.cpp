#include <QApplication>
#include <QPainter>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QWidget>

#include "song_delegate.h"
#include "song_text.h"
#include "themed_icon.h"

// 歌名与歌手之间的间距。
constexpr int kArtistSpacing = 10;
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
    const bool dark = qApp->property("darkMode").toBool();
    const QColor accent(dark ? "#74B6FF" : "#0D5DBC");
    const bool song = layout_ == rows::all_songs || index.parent().isValid();
    const bool first_column = index.column() == 0;
    const bool playing = song && index.siblingAtColumn(0).data(kPlayingRole).toBool();
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;

    // 首列连同左侧缩进区一起绘制，整行只有一种底色。
    QRect row = option.rect;
    if (first_column) row.setLeft(0);
    if (selected)
        painter->fillRect(row, QColor(dark ? "#30445F" : "#D5E1F0"));
    else if (playing)
        painter->fillRect(row, QColor(dark ? "#1F3A58" : "#E4F0FF"));
    else if (hovered)
        painter->fillRect(row, QColor(dark ? "#223042" : "#EEF3FA"));
    if (song)
    {
        painter->setPen(QColor(dark ? "#3B4C61" : "#E8EDF5"));
        painter->drawLine(row.bottomLeft(), row.bottomRight());
    }
    // 不用 setAllColumnsShowFocus：Fusion 会在整行上叠加自己的渐变和边框。
    const auto* view = qobject_cast<const QTreeWidget*>(option.widget);
    if (view != nullptr && view->hasFocus() && view->currentIndex().siblingAtColumn(index.column()) == index)
    {
        painter->setPen(accent);
        painter->drawLine(row.bottomLeft(), row.bottomRight());
    }
    if (playing && first_column) painter->fillRect(QRect(row.topLeft(), QSize(3, row.height())), accent);

    QRect text = option.rect.adjusted(4, 0, -12, 0);
    if (first_column) text.setLeft(layout_ == rows::all_songs ? 10 : song ? kGroupArrowWidth + kNestedSongIndent : kGroupArrowWidth);
    const bool columns = song && first_column && option.widget != nullptr && option.widget->width() >= kSongColumnsWidth;
    // 分列时歌名占一半宽度，其余由歌手和专辑平分。
    const int title_width = columns ? text.width() / 2 - kColumnSpacing : text.width();
    if (first_column && !song && index.model()->hasChildren(index))
    {
        QRect arrow(0, 0, 18, 18);
        arrow.moveCenter(QRect(0, row.top(), kGroupArrowWidth, row.height()).center());
        (option.state & QStyle::State_Open ? expanded_icon_ : collapsed_icon_).paint(painter, arrow);
    }

    QFont font = option.font;
    font.setPointSize(option.widget != nullptr && option.widget->width() >= 460 ? 11 : 10);
    const QFontMetrics regular(font);
    // 按垂直居中绘制时，中文后备字体会改变行高，时长与歌名会错开；改为整行共用由主字体决定的基线。
    const int baseline = text.top() + (text.height() - regular.height()) / 2 + regular.ascent();
    const QColor secondary(dark ? "#A2B2C7" : "#526279");
    QFont main_font = font;
    main_font.setBold(playing || !song);
    const QFontMetrics metrics(main_font);
    const QString main_text = metrics.elidedText(index.data().toString(), Qt::ElideRight, title_width);
    const int main_width = metrics.horizontalAdvance(main_text);
    painter->setFont(main_font);
    painter->setPen(playing ? accent : song && first_column ? QColor(dark ? "#E6EDF7" : "#26364E") : secondary);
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

void update_duration_column_width(QTreeWidget* tree)
{
    QFont duration_font = tree->font();
    duration_font.setPointSize(11);
    duration_font.setBold(true);
    const QFontMetrics metrics(duration_font);
    int text_width = metrics.horizontalAdvance(QStringLiteral("--:--"));
    for (QTreeWidgetItemIterator it(tree); *it != nullptr; ++it)
    {
        text_width = qMax(text_width, metrics.horizontalAdvance((*it)->text(1)));
    }
    tree->setColumnWidth(1, qMax(text_width + 24, 64));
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
