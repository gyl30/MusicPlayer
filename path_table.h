#ifndef PATH_TABLE_H
#define PATH_TABLE_H

#include <QList>
#include <QString>

class path_table
{
    static constexpr int block_size = 1024;
    struct block
    {
        QString text;
        QList<qsizetype> offsets{0};
    };

   public:
    qsizetype size() const { return count_; }
    bool isEmpty() const { return count_ == 0; }

    QStringView view(qsizetype i) const
    {
        const auto& part = blocks_.at(i / block_size);
        const auto row = i % block_size;
        const auto start = part.offsets.at(row);
        return QStringView(part.text).sliced(start, part.offsets.at(row + 1) - start);
    }

    QString at(qsizetype i) const { return view(i).toString(); }

    void append(QStringView path)
    {
        if (count_ % block_size == 0) blocks_.append(block{});
        auto& part = blocks_.last();
        part.text.append(path);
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
        part.text.replace(part.offsets.at(row), length, path);
        for (auto j = row + 1; j < part.offsets.size(); ++j) part.offsets[j] += path.size() - length;
    }

   private:
    QList<block> blocks_;
    qsizetype count_ = 0;
};
#endif
