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
