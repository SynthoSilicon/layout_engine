# Read by ctest itself (the TEST_INCLUDE_FILES directory property) before it
# runs anything: turns on the saved-value checks (src/core/saved_value_check.hpp)
# for every test, an extension's included. LE_CHECK_SAVED_VALUES=0 turns them off.
if(NOT DEFINED ENV{LE_CHECK_SAVED_VALUES})
    set(ENV{LE_CHECK_SAVED_VALUES} 1)
endif()
