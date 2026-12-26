#ifndef LIST_EMPTY_HINT_H
#define LIST_EMPTY_HINT_H

#include <QPushButton>
#include <QWidget>

class QAbstractItemView;
class QLabel;

// 列表没有可显示内容时，居中覆盖在列表上的说明文字和可选的操作按钮。
class list_empty_hint final : public QWidget
{
    Q_OBJECT

   public:
    explicit list_empty_hint(QAbstractItemView* view);

    // action 为空时不显示按钮。
    void show_message(const QString& message, const QString& action = {}, const QString& compact_message = {});
    void show_import(const QString& message);
    void show_no_match(const QString& keyword);

   signals:
    void action_clicked(QPushButton* button);

   protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

   private:
    void arrange();
    QAbstractItemView* view_;
    QString message_;
    QString compact_message_;
    QLabel* label_ = nullptr;
    QPushButton* button_ = nullptr;
};

#endif
