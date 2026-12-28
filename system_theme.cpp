#include "system_theme.h"
#include "app_theme.h"

#include <QApplication>
#include <QStyleHints>

#ifdef Q_OS_LINUX
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingReply>
#include <QDBusVariant>

namespace
{
constexpr auto kService = "org.freedesktop.portal.Desktop";
constexpr auto kPath = "/org/freedesktop/portal/desktop";
constexpr auto kSettings = "org.freedesktop.portal.Settings";
constexpr auto kAppearance = "org.freedesktop.appearance";
constexpr auto kScheme = "color-scheme";

class portal_settings final : public QObject
{
    Q_OBJECT

public:
    explicit portal_settings(QObject* parent) : QObject(parent)
    {
        // Qt 6.2 按名称解析槽参数，首次读取前需显式注册，否则只能读到初始配色。
        qRegisterMetaType<QDBusVariant>();
        auto bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) return;
        if (!bus.connect(kService, kPath, kSettings, "SettingChanged", this, SLOT(setting_changed(QString,QString,QDBusVariant))))
        {
            qWarning("无法订阅桌面配色变化");
        }
        auto message = QDBusMessage::createMethodCall(kService, kPath, kSettings, "Read");
        message << QString(kAppearance) << QString(kScheme);
        auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(message), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher* call)
        {
            const QDBusPendingReply<QDBusVariant> reply = *call;
            call->deleteLater();
            // 订阅与首次读取之间可能已经发生切换，旧回复不能覆盖最新通知。
            if (!changed_ && !reply.isError()) apply_scheme(reply.value().variant());
        });
    }

private slots:
    void setting_changed(const QString& name_space, const QString& key, const QDBusVariant& value)
    {
        if (name_space != kAppearance || key != kScheme) return;
        if (apply_scheme(value.variant())) changed_ = true;
    }

private:
    static bool apply_scheme(QVariant value)
    {
        // 旧门户的 Read 比 SettingChanged 多包一层 variant。
        if (value.metaType() == QMetaType::fromType<QDBusVariant>()) value = value.value<QDBusVariant>().variant();
        if (value.metaType().id() != QMetaType::UInt || value.toUInt() > 2) return false;
        // 1 为暗色，2 为亮色，0 表示恢复默认外观。
        apply_system_theme(value.toUInt() == 1);
        return true;
    }

    bool changed_ = false;
};
}  // namespace

#include "system_theme.moc"
#elif QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
#include <QEvent>
#include <QPalette>

namespace
{
class palette_monitor final : public QObject
{
public:
    using QObject::QObject;

    static void refresh()
    {
        const auto palette = QGuiApplication::palette();
        apply_system_theme(palette.window().color().lightness() < palette.windowText().color().lightness());
    }

    bool eventFilter(QObject* object, QEvent* event) override
    {
        if (object == qApp && event->type() == QEvent::ApplicationPaletteChange) refresh();
        return false;
    }
};
}  // namespace
#endif

void watch_system_theme()
{
#ifdef Q_OS_LINUX
    new portal_settings(qApp);
#elif QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    auto* hints = QGuiApplication::styleHints();
    const auto update = [](Qt::ColorScheme scheme)
    {
        if (scheme != Qt::ColorScheme::Unknown) apply_system_theme(scheme == Qt::ColorScheme::Dark);
    };
    QObject::connect(hints, &QStyleHints::colorSchemeChanged, qApp, update);
    update(hints->colorScheme());
#else
    qApp->installEventFilter(new palette_monitor(qApp));
    palette_monitor::refresh();
#endif
}
