#ifndef PATH_TABLE_H
#define PATH_TABLE_H

#include <QBitArray>
#include <QList>
#include <QString>
#include <QStringBuilder>

class path_table
{
    static constexpr int block_size = 1024;

    struct block
    {
        QString directory;
        QString text;
        QList<qsizetype> offsets{0};
        QBitArray outside;

        QStringView suffix(qsizetype row, QStringView path)
        {
            const bool shared = path.startsWith(directory);
            if (!shared && outside.isEmpty()) outside.resize(block_size);
            if (!outside.isEmpty()) outside.setBit(row, !shared);
            return shared ? path.sliced(directory.size()) : path;
        }
    };

   public:
    struct path_view
    {
        QStringView prefix;
        QStringView suffix;

        int compare(QStringView path) const
        {
            const auto order = prefix.compare(path.left(prefix.size()));
            return order ? order : suffix.compare(path.sliced(prefix.size()));
        }

        bool operator==(QStringView path) const { return compare(path) == 0; }
        bool operator<(QStringView path) const { return compare(path) < 0; }

        bool operator<(path_view other) const
        {
            if (prefix.size() == other.prefix.size())
            {
                const auto order = prefix.compare(other.prefix);
                return order ? order < 0 : suffix < other.suffix;
            }
            const auto n = qMin(prefix.size(), other.prefix.size());
            const auto order = prefix.left(n).compare(other.prefix.left(n));
            if (order) return order < 0;
            if (n == other.prefix.size()) return path_view{prefix.sliced(n), suffix} < other.suffix;
            return path_view{other.prefix.sliced(n), other.suffix}.compare(suffix) > 0;
        }
    };

    qsizetype size() const { return count_; }
    bool isEmpty() const { return count_ == 0; }

    path_view view(qsizetype i) const
    {
        const auto& part = blocks_.at(i / block_size);
        const auto row = i % block_size;
        const auto start = part.offsets.at(row);
        const bool outside = !part.outside.isEmpty() && part.outside.testBit(row);
        return {outside ? QStringView{} : QStringView(part.directory),
                QStringView(part.text).sliced(start, part.offsets.at(row + 1) - start)};
    }

    QString at(qsizetype i) const
    {
        const auto path = view(i);
        return path.prefix % path.suffix;
    }

    void append(QStringView path)
    {
        if (count_ % block_size == 0)
        {
            blocks_.append(block{});
            blocks_.last().directory = path.left(path.lastIndexOf(u'/') + 1).toString();
        }
        auto& part = blocks_.last();
        part.text.append(part.suffix(count_ % block_size, path));
        part.offsets.append(part.text.size());
        ++count_;
        if (count_ % block_size == 0)
        {
            part.text.squeeze();
            part.offsets.squeeze();
        }
    }

    void replace(qsizetype i, const QString& path)
    {
        auto& part = blocks_[i / block_size];
        const auto row = i % block_size;
        const auto length = part.offsets.at(row + 1) - part.offsets.at(row);
        const auto suffix = part.suffix(row, path);
        part.text.replace(part.offsets.at(row), length, suffix.data(), suffix.size());
        for (auto j = row + 1; j < part.offsets.size(); ++j) part.offsets[j] += suffix.size() - length;
    }

   private:
    QList<block> blocks_;
    qsizetype count_ = 0;
};
#endif
