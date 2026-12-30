#ifndef FILTERED_SELECTION_MODEL_H
#define FILTERED_SELECTION_MODEL_H

#include <QAbstractItemView>
#include <QItemSelectionModel>
#include <functional>
#include <utility>

class filtered_selection_model final : public QItemSelectionModel
{
   public:
    static void install(QAbstractItemView* view, std::function<void()> clear_hidden)
    {
        auto* previous = view->selectionModel();
        view->setSelectionModel(new filtered_selection_model(view, std::move(clear_hidden)));
        delete previous;
    }

    using QItemSelectionModel::select;
    void select(const QItemSelection& selection, SelectionFlags command) override
    {
        if (command.testFlag(Clear)) clear_hidden_();
        QItemSelectionModel::select(selection, command);
    }

   private:
    filtered_selection_model(QAbstractItemView* view, std::function<void()> clear_hidden)
        : QItemSelectionModel(view->model(), view), clear_hidden_(std::move(clear_hidden)) {}

    std::function<void()> clear_hidden_;
};

#endif
