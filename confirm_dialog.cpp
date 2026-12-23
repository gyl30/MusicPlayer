#include <QMessageBox>
#include <QPushButton>

#include "confirm_dialog.h"

bool confirm_action(QWidget* parent, const QString& title, const QString& message, const QString& action)
{
    QMessageBox box(QMessageBox::Question, title, message, QMessageBox::Yes | QMessageBox::Cancel, parent);
    box.button(QMessageBox::Yes)->setText(action);
    box.button(QMessageBox::Cancel)->setText("取消");
    box.setDefaultButton(QMessageBox::Cancel);
    return box.exec() == QMessageBox::Yes;
}

void warn_save_failed(QWidget* parent, const QString& summary)
{
    QMessageBox::warning(parent, "保存失败", summary + "，请检查磁盘空间和文件访问权限后重试。");
}
