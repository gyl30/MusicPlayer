#ifndef MUSIC_IMPORT_H
#define MUSIC_IMPORT_H

#include <QStringList>
#include <QUrl>
#include <optional>

class QWidget;
class playlist_manager;

namespace music_import
{
using target = std::optional<qint64>;
void choose_files(QWidget* parent, playlist_manager* manager, target playlist = {});
void choose_folder(QWidget* parent, playlist_manager* manager, target playlist = {});
void drop(QWidget* parent, playlist_manager* manager, qint64 playlist, const QList<QUrl>& urls);
void from_library(QWidget* parent, playlist_manager* manager, qint64 playlist, const QStringList& paths);
}
#endif
