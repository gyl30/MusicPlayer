#include <QAbstractItemView>
#include <QEvent>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "list_empty_hint.h"

list_empty_hint::list_empty_hint(QAbstractItemView* view) : QWidget(view->viewport()), view_(view)
{
    setObjectName("listEmptyHint");
    label_ = new QLabel(this);
    label_->setObjectName("listEmptyHintText");
    label_->setAlignment(Qt::AlignCenter);
    label_->setWordWrap(true);
    label_->setTextFormat(Qt::PlainText);
    // 说明文字不拦截鼠标，列表的右键菜单和拖放仍可使用。
    label_->setAttribute(Qt::WA_TransparentForMouseEvents);
    button_ = new QPushButton(this);
    button_->setObjectName("listEmptyHintButton");
    connect(button_, &QPushButton::clicked, this, [this] { emit action_clicked(button_); });

    auto* layout = new QVBoxLayout(this);
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    layout->setContentsMargins(4, 0, 4, 0);
    layout->setSpacing(12);
    layout->addStretch();
    layout->addWidget(label_);
    layout->addWidget(button_, 0, Qt::AlignHCenter);
    layout->addStretch();

    view->viewport()->installEventFilter(this);
    hide();
}

void list_empty_hint::show_message(const QString& message, const QString& action, const QString& compact_message)
{
    message_ = message;
    compact_message_ = compact_message;
    button_->setText(action);
    arrange();
    show();
    raise();
}

void list_empty_hint::show_import(const QString& message)
{
    show_message(message, "添加音乐", "拖入音乐，或点上方＋添加");
}

void list_empty_hint::arrange()
{
    QRect area = view_->viewport()->rect();
    // 空歌单仍有可操作的标题行，提示只能占用最后一行以下的空白。
    if (auto* tree = qobject_cast<QTreeWidget*>(view_); tree && !compact_message_.isEmpty())
    {
        for (int i = tree->topLevelItemCount() - 1; i >= 0; --i)
        {
            const auto* item = tree->topLevelItem(i);
            if (item->isHidden()) continue;
            area.setTop(qBound(0, tree->visualItemRect(item).bottom() + 1, area.height()));
            break;
        }
    }
    const bool compact = !compact_message_.isEmpty() && area.height() < 96;
    label_->setText(compact ? compact_message_ : message_);
    button_->setVisible(!compact && !button_->text().isEmpty());
    setGeometry(area);
}

void list_empty_hint::show_no_match(const QString& keyword)
{
    // 没有空格的长关键词无法换行，只显示开头。
    constexpr int kMaxLength = 20;
    show_message(QString("没有找到匹配“%1”的歌曲").arg(keyword.size() > kMaxLength ? keyword.left(kMaxLength) + "…" : keyword));
}

bool list_empty_hint::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && event->type() == QEvent::Resize)
    {
        arrange();
    }
    return QWidget::eventFilter(watched, event);
}
