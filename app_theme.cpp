#include <QApplication>
#include <QFile>
#include <QFont>
#include <QSettings>
#include <array>

#include "app_theme.h"

namespace
{
constexpr const char* kThemeProperty = "theme";
constexpr const char* kThemeSetting = "appearance/theme";
constexpr const char* kLightThemeSetting = "appearance/lightTheme";
constexpr const char* kSystemDarkSetting = "appearance/systemDark";

struct theme_entry
{
    app_theme theme;
    const char* name;
    const char* style_sheet;
};

constexpr std::array<theme_entry, 4> kThemes{{
    {app_theme::light, "light", ":/style/stylesheet.qss"},
    {app_theme::dark, "dark", ":/style/stylesheet-dark.qss"},
    {app_theme::xp, "xp", ":/style/stylesheet-xp.qss"},
    {app_theme::mac, "mac", ":/style/stylesheet-mac.qss"},
}};

app_theme theme_from_name(const QString& name, app_theme fallback)
{
    for (const auto& entry : kThemes)
    {
        if (name == entry.name) return entry.theme;
    }
    return fallback;
}
}  // namespace

app_theme current_theme() { return static_cast<app_theme>(qApp->property(kThemeProperty).toInt()); }

app_theme saved_theme()
{
    const QSettings settings("MusicPlayer", "MusicPlayer");
    // 旧版本只保存是否使用暗色。
    const auto fallback = settings.value("appearance/dark", false).toBool() ? app_theme::dark : app_theme::light;
    return theme_from_name(settings.value(kThemeSetting).toString(), fallback);
}

void apply_app_theme(app_theme theme)
{
    const theme_entry& entry = kThemes.at(static_cast<size_t>(theme));
    QFile style(entry.style_sheet);
    if (!style.open(QIODevice::ReadOnly)) return;
    // 字体不写在样式表里：换掉样式表后，列表内部的控件不会恢复原来的字体。
    static const QFont default_font = QApplication::font();
    QFont font = default_font;
    if (theme == app_theme::xp) font.setFamilies({"Tahoma", "Noto Sans", "Noto Sans CJK SC", "Microsoft YaHei"});
    if (theme == app_theme::mac) font.setFamilies({"Lucida Grande", "Helvetica Neue", "PingFang SC", "Noto Sans", "Noto Sans CJK SC", "Microsoft YaHei"});
    QApplication::setFont(font);
    qApp->setProperty(kThemeProperty, static_cast<int>(theme));
    qApp->setStyleSheet(QString::fromUtf8(style.readAll()));
    QSettings settings("MusicPlayer", "MusicPlayer");
    settings.setValue(kThemeSetting, entry.name);
    if (theme != app_theme::dark) settings.setValue(kLightThemeSetting, entry.name);
}

void apply_system_theme(bool dark)
{
    QSettings settings("MusicPlayer", "MusicPlayer");
    if (settings.value(kSystemDarkSetting, false).toBool() == dark) return;

    auto target = app_theme::dark;
    if (!dark)
    {
        target = theme_from_name(settings.value(kLightThemeSetting).toString(), app_theme::light);
        if (target == app_theme::dark) target = app_theme::light;
    }
    if (current_theme() != target) apply_app_theme(target);
    if (current_theme() == target) settings.setValue(kSystemDarkSetting, dark);
}
