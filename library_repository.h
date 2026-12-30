#ifndef LIBRARY_REPOSITORY_H
#define LIBRARY_REPOSITORY_H

#include "library_catalog.h"
#include <QFuture>
#include <QObject>
#include <QThreadPool>

class playlist_manager;

class library_repository final : public QObject
{
   public:
    using snapshot = std::shared_ptr<const library_catalog>;
    explicit library_repository(playlist_manager* manager);
    QFuture<snapshot> request(library_grouping mode);

   private:
    playlist_manager* manager_;
    QThreadPool reader_;
    QHash<library_grouping, QFuture<snapshot>> requests_;
};
#endif
