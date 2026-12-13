# Negative compile targets for the purity gate (T1.1).
#
# Added with EXCLUDE_FROM_ALL: a normal build never touches them. Each target gets only the
# link interface under test, so a Gui header in this layer has no include path to resolve.
add_executable(tide_purity_negative_core negative_core.cpp)
target_link_libraries(tide_purity_negative_core PRIVATE tide_core)

add_executable(tide_purity_negative_services negative_services.cpp)
target_link_libraries(tide_purity_negative_services PRIVATE tide_services)
