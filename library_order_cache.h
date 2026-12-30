#ifndef LIBRARY_ORDER_CACHE_H
#define LIBRARY_ORDER_CACHE_H

#include "library_catalog.h"

class QSqlDatabase;

// 只缓存分组和排列。歌曲路径、时长和播放信息始终来自数据库。
class library_order_cache
{
   public:
    library_order_cache(QSqlDatabase db, library_grouping mode);
    std::shared_ptr<library_catalog> restore();
    std::shared_ptr<library_catalog> refresh(QSqlDatabase db) const;
    bool merge(library_catalog& catalog, const QHash<track_id, Song>& changed = {},
               const library_catalog::key_lookup& lookup = {}) const;
    void save(const library_catalog& catalog) const;

   private:
    library_grouping mode_;
    QString file_;
    QByteArray format_;
    QHash<qint64, QByteArray> versions_;
    QByteArray base_;
    std::shared_ptr<library_catalog> previous_;
    QSet<qint64> dirty_;
};
#endif
