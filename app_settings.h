#pragma once

#include <QSettings>

class app_settings final : public QSettings
{
public:
    app_settings() : QSettings(defaultFormat(), UserScope, QStringLiteral("MusicPlayer"), QStringLiteral("MusicPlayer")) {}
};
