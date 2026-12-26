#ifndef TXTREADER_SCOPED_EXIT_H
#define TXTREADER_SCOPED_EXIT_H

#include <QScopeGuard>
#include <utility>

template <typename Callback>
auto make_scoped_exit(Callback&& callback)
{
    // 保留清理失败时不向析构函数外传播异常的约定。
    return qScopeGuard([fn = std::forward<Callback>(callback)]() mutable noexcept {
        try
        {
            fn();
        }
        catch (...)
        {
        }
    });
}

#define SCOPED_CONCAT_(x, y) x##y
#define SCOPED_CONCAT(x, y) SCOPED_CONCAT_(x, y)
#define SCOPED_UNIQUE_NAME(prefix) SCOPED_CONCAT(prefix, __LINE__)
#define DEFER(code) auto SCOPED_UNIQUE_NAME(scoped) = make_scoped_exit([&]() { code; })

#endif
