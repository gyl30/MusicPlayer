#ifndef CONFIRM_DIALOG_H
#define CONFIRM_DIALOG_H

#include <QString>

class QWidget;

// 确认不可撤销的操作。action 是确认按钮上的具体动作（如“删除”），默认按钮为“取消”。
bool confirm_action(QWidget* parent, const QString& title, const QString& message, const QString& action);

#endif
