add_library(panopticontrol_sqlite INTERFACE)
if(WIN32)
  # Windows SDK import library and the SQLite runtime supplied with Windows.
  target_link_libraries(panopticontrol_sqlite INTERFACE winsqlite3)
else()
  find_package(SQLite3 3.24 REQUIRED)
  target_link_libraries(panopticontrol_sqlite INTERFACE SQLite::SQLite3)
endif()
