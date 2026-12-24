#ifndef DEFAULT_COVER_H
#define DEFAULT_COVER_H

#include <QImage>
#include <QString>

// 为没有封面的歌曲画一张封面。配色和图案由文件路径决定，同一首歌每次都相同。
[[nodiscard]] QImage default_cover(const QString& file_path);

#endif
