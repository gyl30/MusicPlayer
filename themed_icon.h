#ifndef THEMED_ICON_H
#define THEMED_ICON_H

#include <QIcon>
#include <QString>

enum class icon_place
{
    content,
    // 标题栏在 XP 主题下是深蓝色，图标改用白色。
    title_bar
};

// 随主题变化的 SVG 图标：每次绘制时选用当前主题的画法和颜色，切换主题后控件重绘即生效。
QIcon themed_icon(const QString& resource, icon_place place = icon_place::content);

#endif
