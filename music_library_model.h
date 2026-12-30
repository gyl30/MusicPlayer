#ifndef MUSIC_LIBRARY_MODEL_H
#define MUSIC_LIBRARY_MODEL_H

#include <QAbstractItemModel>
#include "library_catalog.h"

class track_paths;
class track_store;
class track_search;

class music_library_model final : public QAbstractItemModel
{
   public:
    explicit music_library_model(QObject* parent, std::shared_ptr<track_store> store = {},
                                 std::shared_ptr<track_paths> paths = {});
    using grouping = library_grouping;

    int columnCount(const QModelIndex& = {}) const override { return 2; }
    int rowCount(const QModelIndex& parent = {}) const override;
    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
    QModelIndex parent(const QModelIndex& index) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;

    void install(library_catalog catalog);
    bool complete_preview(library_catalog& catalog);
    std::shared_ptr<const track_search> snapshot() const;
    bool empty() const { return catalog_.ids.isEmpty(); }
    bool preview() const { return !empty() && catalog_.rows.isEmpty(); }
    bool lazy() const { return !empty() && catalog_.eager.isEmpty(); }
    grouping mode() const { return catalog_.mode; }
    void load(QList<LibrarySong> entries, grouping mode, bool review);
    bool apply(const library_changes& changes);
    bool contains_path(const QString& path) const { return position(path) >= 0; }
    void invalidate_availability();
    void update_tags(const QMap<QString, scanned_song>& tags);
    void regroup(grouping mode);
    void filter(const QString& keyword);
    const QString& keyword() const { return filter_; }
    void set_playing_path(const QString& path);
    QModelIndex find_song(const QString& path) const;
    const QStringList& paths() const { return catalog_.paths(); }
    const QSet<QString>& durations() const { return catalog_.durations; }

   private:
    int position(const QString& path) const;
    void project();
    void update_indexed_tags(const QMap<QString, scanned_song>& tags);
    const Song* detail(int pos) const;
    QHash<int, Song> pending_metadata_;
    QHash<int, QString> pending_text_;
    bool is_group(const QModelIndex& index) const;

    std::shared_ptr<track_store> store_;
    std::shared_ptr<track_paths> paths_;
    mutable QHash<int, bool> available_;
    library_catalog catalog_;
    struct location
    {
        int parent = -1;
        int row = -1;
    };
    QList<location> locations_;
    QList<int> visible_groups_;
    QString playing_path_;
    QString filter_;
};
#endif
