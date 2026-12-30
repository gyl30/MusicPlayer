#ifndef SEARCH_BLOCKS_H
#define SEARCH_BLOCKS_H

#include <QSqlDatabase>
#include <QSqlQuery>

namespace search_blocks
{
constexpr int shift = 10;
constexpr qint64 size = 1 << shift;

inline bool installed(QSqlDatabase db)
{
    QSqlQuery query(db);
    return query.exec("SELECT 1 FROM sqlite_master WHERE type='table' AND name='SearchBlocks' AND "
                      "(SELECT count(*) FROM sqlite_master WHERE type='trigger' AND tbl_name='Songs' AND "
                      "name IN ('SearchBlockInsert','SearchBlockDelete','SearchBlockUpdate'))=3") && query.next();
}
}

#endif
