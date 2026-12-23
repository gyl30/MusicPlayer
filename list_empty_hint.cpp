#include <QAbstractItemView>
#include <QEvent>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "list_empty_hint.h"

list_empty_hint::list_empty_hint(QAbstractItemView* view) : QWidget(view->viewport())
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
    layout->setSpacing(12);
    layout->addStretch();
    layout->addWidget(label_);
    layout->addWidget(button_, 0, Qt::AlignHCenter);
    layout->addStretch();

    view->viewport()->installEventFilter(this);
    hide();
}

void list_empty_hint::show_message(const QString& message, const QString& action)
{
    label_->setText(message);
    button_->setText(action);
    button_->setVisible(!action.isEmpty());
    setGeometry(parentWidget()->rect());
    show();
    raise();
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
        setGeometry(parentWidget()->rect());
    }
    return QWidget::eventFilter(watched, event);
}
