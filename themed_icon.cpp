#include <QApplication>
#include <QFile>
#include <QIconEngine>
#include <QPainter>
#include <QStyle>
#include <QStyleOption>
#include <QSvgRenderer>
#include <array>

#include "app_theme.h"
#include "themed_icon.h"

namespace
{
// 图标原色（为亮色背景设计）与其他主题下的替换色。
struct icon_color
{
    const char* light;
    const char* dark;
    const char* xp;
    const char* mac;
};

constexpr icon_color kColors[] = {
    {"#2B2E34", "#E3E5E9", "#173F8A", "#333333"},  // 主要控件
    {"#5B616B", "#AEB3BB", "#3F5480", "#555555"},  // 次要控件
    {"#A6ABB3", "#5D626B", "#ACA899", "#A3A3A3"},  // 不可用状态，需比次要控件更暗
    {"#1478E8", "#61ACFA", "#C25700", "#1F63C6"},  // 强调色
};

const char* replacement(const icon_color& color, app_theme theme)
{
    switch (theme)
    {
        case app_theme::dark: return color.dark;
        case app_theme::xp: return color.xp;
        case app_theme::mac: return color.mac;
        default: return color.light;
    }
}

// XP 和 Mac 主题有各自画法的图标，放在同名的子目录里；没有专用图标时使用通用的。
QString theme_resource(const QString& resource, app_theme theme)
{
    if (theme != app_theme::xp && theme != app_theme::mac) return resource;
    QString specific = resource;
    specific.replace(":/icons/", theme == app_theme::xp ? ":/icons/xp/" : ":/icons/mac/");
    return QFile::exists(specific) ? specific : resource;
}

class themed_svg_engine final : public QIconEngine
{
   public:
    themed_svg_engine(QString resource, icon_place place) : resource_(std::move(resource)), place_(place) {}

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State /*state*/) override
    {
        QSvgRenderer renderer(svg_data(mode == QIcon::Selected));
        renderer.render(painter, rect);
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        // Mac 主题的窗口按钮不显示图标，图标尺寸为 0，在空图片上绘制会不断产生警告。
        if (size.isEmpty()) return {};
        QPixmap result(size);
        result.fill(Qt::transparent);
        {
            QPainter painter(&result);
            paint(&painter, QRect(QPoint(0, 0), size), mode, state);
        }
        if (mode == QIcon::Disabled)
        {
            QStyleOption option;
            option.palette = QApplication::palette();
            return QApplication::style()->generatedIconPixmap(QIcon::Disabled, result, &option);
        }
        return result;
    }

    QIconEngine* clone() const override { return new themed_svg_engine(resource_, place_); }

   private:
    [[nodiscard]] QByteArray svg_data(bool selected)
    {
        const app_theme theme = current_theme();
        // XP 主题的标题栏和选中行、Mac 主题的选中行都是深蓝色。
        const bool white = (theme == app_theme::xp && (selected || place_ == icon_place::title_bar)) || (theme == app_theme::mac && selected);
        QByteArray& data = data_[white ? kWhiteIndex : static_cast<size_t>(theme)];
        if (data.isEmpty())
        {
            QFile file(theme_resource(resource_, theme));
            if (file.open(QFile::ReadOnly)) data = file.readAll();
            if (theme != app_theme::light)
            {
                for (const icon_color& color : kColors) data.replace(color.light, white ? "#FFFFFF" : replacement(color, theme));
            }
        }
        return data;
    }

    static constexpr size_t kWhiteIndex = 4;

    QString resource_;
    icon_place place_;
    // 四种主题和纯白图标各自的内容，首次使用时生成。
    std::array<QByteArray, kWhiteIndex + 1> data_;
};
}  // namespace

QIcon themed_icon(const QString& resource, icon_place place) { return QIcon(new themed_svg_engine(resource, place)); }
