#pragma once
// Checks extensions register at run time (le::ext::Registry::add_create_check
// and the rest) for their own classes: the generated le::edit create/update/
// delete ops of an extension's class run each one before changing anything,
// after their own checks, and refuse the edit with its message. They're
// registered globally (one list per class, per binary), like every Registry
// entry, and see only the Root.

#include "database.hpp"

#include <optional>
#include <string>
#include <vector>

namespace le::edit
{
    template <class DataT>
    using CreateCheck = std::optional<std::string> (*)(const Root &, const DataT &data);
    template <class DataT, class ChangesT>
    using UpdateCheck = std::optional<std::string> (*)(const Root &, const DataT &before, const ChangesT &changes);
    template <class IdT>
    using DeleteCheck = std::optional<std::string> (*)(const Root &, IdT id);

    /// @brief The registered create checks of the class whose data is DataT.
    template <class DataT>
    std::vector<CreateCheck<DataT>> &create_checks()
    {
        static std::vector<CreateCheck<DataT>> checks;
        return checks;
    }

    /// @brief The registered update checks of the class whose data is DataT.
    template <class DataT, class ChangesT>
    std::vector<UpdateCheck<DataT, ChangesT>> &update_checks()
    {
        static std::vector<UpdateCheck<DataT, ChangesT>> checks;
        return checks;
    }

    /// @brief The registered delete checks of the class whose id is IdT.
    template <class IdT>
    std::vector<DeleteCheck<IdT>> &delete_checks()
    {
        static std::vector<DeleteCheck<IdT>> checks;
        return checks;
    }
}
