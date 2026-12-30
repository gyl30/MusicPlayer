#ifndef LIBRARY_MAINTENANCE_H
#define LIBRARY_MAINTENANCE_H

#include <QObject>
#include <QStringList>
#include <optional>

class database_manager;
class QWidget;

enum class maintenance_action { clean_playlists, clean_library, rescan };

struct maintenance_song
{
    qint64 id;
    QString path;
    QList<qint64> playlists;
};

class library_maintenance : public QObject
{
    Q_OBJECT
   public:
    explicit library_maintenance(database_manager* db, QObject* parent);
    void cleanup(QWidget* owner, maintenance_action action);
    bool rescan(std::optional<QStringList> selected = std::nullopt);

   signals:
    void removing(const QStringList& paths);
    void cleaned(const QStringList& removed, const QList<qint64>& playlists);
    void failed();

   private:
    void inspect(QWidget* owner, maintenance_action action, std::optional<QStringList> selected);
    database_manager* db_;
};

#endif
