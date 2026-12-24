#ifndef APP_THEME_H
#define APP_THEME_H

enum class app_theme
{
    light,
    dark,
    xp,
    mac
};

// 当前生效的主题，尚未设置时为亮色。
[[nodiscard]] app_theme current_theme();
// 上次使用的主题。
[[nodiscard]] app_theme saved_theme();
// 对整个程序应用主题并保存；样式表无法读取时保持原来的主题。
void apply_app_theme(app_theme theme);

#endif
