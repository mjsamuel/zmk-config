if(CONFIG_ZMK_DISPLAY AND CONFIG_NICE_VIEW_BLOB)
  zephyr_library_include_directories(${CMAKE_SOURCE_DIR}/include)
  zephyr_library_sources(src/status_screen.c)
  zephyr_library_sources(src/blob_render.c)
  zephyr_library_sources_ifdef(CONFIG_NICE_VIEW_BLOB_SYNC src/blob_sync.c)

  # Drawing runs many times a second, so here speed is worth the extra flash.
  set_source_files_properties(src/blob_render.c
    TARGET_DIRECTORY ${ZEPHYR_CURRENT_LIBRARY}
    PROPERTIES COMPILE_OPTIONS -O3)
endif()
