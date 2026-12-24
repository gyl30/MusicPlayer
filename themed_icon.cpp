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
};

constexpr icon_color kColors[] = {
    {"#2B2E34", "#E3E5E9", "#173F8A"},  // 主要控件
    {"#5B616B", "#AEB3BB", "#3F5480"},  // 次要控件
    {"#A6ABB3", "#5D626B", "#ACA899"},  // 不可用状态，需比次要控件更暗
    {"#1478E8", "#61ACFA", "#C25700"},  // 强调色
};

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
        // XP 主题的标题栏和选中行都是深蓝色。
        const bool white = theme == app_theme::xp && (selected || place_ == icon_place::title_bar);
        QByteArray& data = data_[white ? kWhiteIndex : static_cast<size_t>(theme)];
        if (data.isEmpty())
        {
            QFile file(resource_);
            if (file.open(QFile::ReadOnly)) data = file.readAll();
            if (theme != app_theme::light)
            {
                for (const icon_color& color : kColors) data.replace(color.light, white ? "#FFFFFF" : theme == app_theme::dark ? color.dark : color.xp);
            }
        }
        return data;
    }

    static constexpr size_t kWhiteIndex = 3;

    QString resource_;
    icon_place place_;
    // 三种主题和纯白图标各自的内容，首次使用时生成。
    std::array<QByteArray, kWhiteIndex + 1> data_;
};
}  // namespace

QIcon themed_icon(const QString& resource, icon_place place) { return QIcon(new themed_svg_engine(resource, place)); }
