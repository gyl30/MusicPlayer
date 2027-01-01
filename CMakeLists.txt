cmake_minimum_required(VERSION 3.21)
project(MusicPlayer VERSION 0.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_VERBOSE_MAKEFILE ON)

if(WIN32)
    add_compile_definitions(SPDLOG_WCHAR_FILENAMES)
endif()

option(ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)

if(ENABLE_ASAN AND ENABLE_TSAN)
    message(FATAL_ERROR "AddressSanitizer (ASan) and ThreadSanitizer (TSan) cannot be enabled at the same time.")
endif()

set(SANITIZER_COMPILE_FLAGS "")
set(SANITIZER_LINK_FLAGS "")
set(HARDENING_FLAGS_COMMON "")
set(HARDENING_FLAGS_PRODUCTION "")
set(HARDENING_LINKER_FLAGS "")

if(MSVC)
    list(APPEND HARDENING_FLAGS_COMMON /W4 /GS /sdl /guard:cf)
    list(APPEND HARDENING_LINKER_FLAGS /DYNAMICBASE /NXCOMPAT /guard:cf)
    if(ENABLE_TSAN OR ENABLE_UBSAN)
        message(FATAL_ERROR "MSVC 配置不支持 ENABLE_TSAN/ENABLE_UBSAN；请使用 GCC 或 Clang。")
    endif()
    if(ENABLE_ASAN)
        # MSVC 的 /RTC1 与 ASan 不兼容。
        string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        list(APPEND SANITIZER_COMPILE_FLAGS /fsanitize=address /Zi)
        list(APPEND SANITIZER_LINK_FLAGS /INCREMENTAL:NO)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    include(CheckCXXCompilerFlag)
    list(APPEND HARDENING_FLAGS_COMMON
        -Wall -Wformat -Wformat=2 -Wconversion -Wimplicit-fallthrough -Werror=format-security
    )
    list(APPEND HARDENING_FLAGS_PRODUCTION
        -fno-delete-null-pointer-checks -fno-strict-overflow -fno-strict-aliasing
    )
    foreach(flag IN ITEMS -fstack-clash-protection -fstack-protector-strong)
        string(MAKE_C_IDENTIFIER "${flag}" flag_id)
        check_cxx_compiler_flag("${flag}" "MUSICPLAYER_HAS_${flag_id}")
        if(MUSICPLAYER_HAS_${flag_id})
            list(APPEND HARDENING_FLAGS_COMMON "${flag}")
        endif()
    endforeach()
    check_cxx_compiler_flag(-ftrivial-auto-var-init=zero MUSICPLAYER_HAS_AUTO_VAR_INIT)
    if(MUSICPLAYER_HAS_AUTO_VAR_INIT)
        list(APPEND HARDENING_FLAGS_PRODUCTION -ftrivial-auto-var-init=zero)
    endif()

    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        check_cxx_compiler_flag(-fcf-protection=full MUSICPLAYER_HAS_CF_PROTECTION)
        if(MUSICPLAYER_HAS_CF_PROTECTION)
            list(APPEND HARDENING_FLAGS_COMMON -fcf-protection=full)
        endif()
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        check_cxx_compiler_flag(-mbranch-protection=standard MUSICPLAYER_HAS_BRANCH_PROTECTION)
        if(MUSICPLAYER_HAS_BRANCH_PROTECTION)
            list(APPEND HARDENING_FLAGS_COMMON -mbranch-protection=standard)
        endif()
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        list(APPEND HARDENING_FLAGS_COMMON -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fPIE -D_GLIBCXX_ASSERTIONS)
        list(APPEND HARDENING_LINKER_FLAGS
            -pie -Wl,-z,noexecstack -Wl,-z,relro -Wl,-z,now
            -Wl,--as-needed -Wl,-z,nodlopen -Wl,--no-copy-dt-needed-entries
        )
    endif()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        list(APPEND HARDENING_FLAGS_COMMON -Wtrampolines)
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 12.0)
            list(APPEND HARDENING_FLAGS_COMMON -Wbidi-chars=any)
        endif()
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 13.0)
            list(APPEND HARDENING_FLAGS_COMMON -fstrict-flex-arrays=3)
        endif()
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 15.0)
            list(APPEND HARDENING_FLAGS_COMMON -fzero-init-padding-bits=all)
        endif()
    endif()

    if(ENABLE_ASAN)
        list(APPEND SANITIZER_COMPILE_FLAGS -fsanitize=address -fno-omit-frame-pointer -g)
        list(APPEND SANITIZER_LINK_FLAGS -fsanitize=address)
    endif()
    if(ENABLE_TSAN)
        list(APPEND SANITIZER_COMPILE_FLAGS -fsanitize=thread -g)
        list(APPEND SANITIZER_LINK_FLAGS -fsanitize=thread)
    endif()
    if(ENABLE_UBSAN)
        list(APPEND SANITIZER_COMPILE_FLAGS -fsanitize=undefined -fno-omit-frame-pointer -g)
        list(APPEND SANITIZER_LINK_FLAGS -fsanitize=undefined)
    endif()
elseif(ENABLE_ASAN OR ENABLE_TSAN OR ENABLE_UBSAN)
    message(FATAL_ERROR "当前编译器未配置 sanitizer 参数。")
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Svg Sql Core5Compat Concurrent)
find_package(SDL2 REQUIRED)
find_package(Boost REQUIRED)

# 只用上游头文件，保留内置 fmt 和 Windows 宽字符文件名设置。
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(spdlog
    URL https://codeload.github.com/gabime/spdlog/tar.gz/refs/tags/v1.15.3
    URL_HASH SHA256=15a04e69c222eb6c01094b5c7ff8a249b36bb22788d72519646fb85feb267e67
    DOWNLOAD_NAME spdlog-1.15.3.tar.gz
    SOURCE_SUBDIR include
)
FetchContent_MakeAvailable(spdlog)
if(WIN32)
    set(FFMPEG_ROOT "" CACHE PATH "FFmpeg 共享库安装目录（include、lib、bin）")
    find_path(FFMPEG_INCLUDE_DIR libavformat/avformat.h PATHS "${FFMPEG_ROOT}/include" NO_DEFAULT_PATH)
    if(NOT FFMPEG_INCLUDE_DIR)
        message(FATAL_ERROR "请用 FFMPEG_ROOT 指定 FFmpeg 5.1 或更新版本的共享库安装目录。")
    endif()
    add_library(FFmpeg INTERFACE)
    target_include_directories(FFmpeg SYSTEM INTERFACE "${FFMPEG_INCLUDE_DIR}")
    foreach(component avformat avcodec avutil swresample)
        find_library(FFMPEG_${component}_LIBRARY NAMES ${component} PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
        if(NOT FFMPEG_${component}_LIBRARY)
            message(FATAL_ERROR "FFMPEG_ROOT 中缺少 ${component} 导入库。")
        endif()
        target_link_libraries(FFmpeg INTERFACE "${FFMPEG_${component}_LIBRARY}")
    endforeach()
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
        libavformat>=59.27.100 libavcodec>=59.37.100 libavutil>=57.28.100 libswresample>=4.7.100
    )
    add_library(FFmpeg ALIAS PkgConfig::FFMPEG)
endif()

set(MUSICPLAYER_SOURCES
    log.cpp
    app_frame.cpp
    app_theme.cpp
    playback_controller.cpp
    track_paths.cpp
    playback_queue.cpp
    playback_session.cpp
    playback_library.cpp
    playlist_manager.cpp
    folder_sync.cpp
    library_maintenance.cpp
    database_manager.cpp
    database_jobs.cpp
    default_cover.cpp
    song_scanner.cpp
    analysis/library_analysis.cpp
    analysis/measurement.cpp
    tag_text.cpp
    themed_icon.cpp
    playlist_search.cpp
    playlist_model.cpp
    playlist_catalog.cpp
    track_store.cpp
    playlist_window.cpp
    player_window.cpp
    scrolling_text_label.cpp
    song_delegate.cpp
    song_text.cpp
    library_catalog.cpp
    library_repository.cpp
    library_order_cache.cpp
    music_library_model.cpp
    music_library_view.cpp
    music_import.cpp
    audio_decoder.cpp
    lyrics_parser.cpp
    audio_player.cpp
    quick_editor.cpp
    list_empty_hint.cpp
    confirm_dialog.cpp
    volumemeter.cpp
    resources.qrc
    tray_icon.cpp
    lyrics_widget.cpp
)

# Compile Qt/FFmpeg/SDL2 application sources once for the player and QtTest.
# Keep main.cpp and tests/playback_tests.cpp as separate translation units.
add_library(musicplayer_core OBJECT ${MUSICPLAYER_SOURCES})
target_compile_options(musicplayer_core PUBLIC
    ${HARDENING_FLAGS_COMMON}
    $<$<CONFIG:Release,RelWithDebInfo>:${HARDENING_FLAGS_PRODUCTION}>
    ${SANITIZER_COMPILE_FLAGS}
)
target_include_directories(musicplayer_core SYSTEM PUBLIC "${spdlog_SOURCE_DIR}/include" ${SDL2_INCLUDE_DIRS})
target_link_options(musicplayer_core INTERFACE ${SANITIZER_LINK_FLAGS})
target_link_libraries(musicplayer_core PUBLIC
    Qt6::Widgets Qt6::Svg Qt6::Sql Qt6::Core5Compat Qt6::Concurrent
    SDL2::SDL2 Boost::boost FFmpeg
)

add_executable(MusicPlayer main.cpp system_theme.cpp)
target_link_libraries(MusicPlayer PRIVATE musicplayer_core)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Qt6 REQUIRED COMPONENTS DBus)
    target_link_libraries(MusicPlayer PRIVATE Qt6::DBus)
endif()

target_link_options(MusicPlayer PRIVATE ${HARDENING_LINKER_FLAGS})

if(WIN32)
    set_target_properties(MusicPlayer PROPERTIES WIN32_EXECUTABLE TRUE)
    target_sources(MusicPlayer PRIVATE packaging/app_icon.rc)
endif()
if(APPLE)
    target_sources(MusicPlayer PRIVATE packaging/app_icon.icns)
    set_source_files_properties(packaging/app_icon.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(MusicPlayer PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_ICON_FILE app_icon.icns
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.gyl30.MusicPlayer
        MACOSX_BUNDLE_BUNDLE_NAME MusicPlayer
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    )
endif()

include(packaging/Packaging.cmake)

option(BUILD_TESTING "Build playback regression tests" OFF)
include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    find_program(FFMPEG_EXECUTABLE ffmpeg REQUIRED)
    add_executable(database_jobs_tests tests/database_jobs_tests.cpp)
    target_link_libraries(database_jobs_tests PRIVATE musicplayer_core Qt6::Test)
    target_include_directories(database_jobs_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME database_jobs COMMAND database_jobs_tests)
    set_tests_properties(database_jobs PROPERTIES TIMEOUT 20 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(playback_tests tests/playback_tests.cpp)
    target_link_libraries(playback_tests PRIVATE musicplayer_core Qt6::Test)
    target_include_directories(playback_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(playback_tests PRIVATE FFMPEG_EXECUTABLE="${FFMPEG_EXECUTABLE}")
    foreach(case folder_refresh renamed_restore_removed nested_folder_watch folder_offline database_connection_lifecycle recording_analysis recording_gain_and_matching lyrics_parse_tags lyrics_time_properties unknown_duration latest_seek paused_seek background_progress exit_while_decoding rapid_switch folder_cover_art external_lyrics gbk_metadata formats invalid_files decoder_open_failure_log log_forwarding playback_underrun_log playback_events_log missing_file_notice startup_seek pause_at_end pause_before_completion_delivery callback_ownership stale_errors short_packets queue_transitions large_library_queue_restore shuffle_history shuffle_new_round library_playback playlist_page_hints mode_boundaries remove_playlist undo_playlist_removal undo_library_removal remove_song delete_ignores_hidden_songs move_playing_song refresh_nodes storage_atomicity storage_minimal_writes transfer_songs song_search short_song_queries drag_songs drop_external_files transfer_failure library_store library_page large_library library_cached_order library_order_blocks shared_library_snapshot library_bulk_import library_transaction_changes large_library_order library_grouping library_selection_kept library_song_paths library_long_duration library_playing_mark library_row_height library_empty_hint library_confirm_buttons cleanup_invalid_files storage_write_failure playback_failure_limit manual_choice_cancels_skip failure_limit_single_dialog shuffle_manual_selection async_import metadata_removed library_only_scan song_tags_scanned library_rescan metadata_update_failure failed_scan_not_repeated metadata_scan_shutdown metadata_path_reuse close_without_tray tray_hint_once theme_toggle system_theme_restore toolbar_fits_narrow_window theme_paint_warnings theme_icon_shapes popup_theme_contrast list_row_background cover_tint group_arrow default_cover_theme default_cover_per_song keyboard_focus_visible ui_controls keyboard_shortcuts stale_ready_seek_callbacks library_views lyrics_follow_theme lyrics_wrapped_repaint lyrics_highlight_repaint lyrics_manual_scroll title_marquee slider_drag_preview title_bar_double_click window_resize_edges responsive_layout indexed_playlist indexed_search_blocks large_playlist_ui svg_library_actions add_button_target_menu add_folder lyrics_icon_states lyrics_popout window_size_restored lyrics_narrow_window lyrics_minimum_width_themes lyrics_small_screen track_info_single_line playlist_row_height song_columns minimum_window_size playback_state_restore_ui playback_state_saved_while_playing mid_stream_format_change seek_across_format_change damaged_flac_frame undecodable_audio_reports_error long_frames latin_tags legacy_tags_rescanned blank_tags_rescanned uppercase_tag_labels prepared_song_handoff manual_song_switch revoke_library_continuation changed_prepared_song changed_prepared_sidecar prepared_audio_output low_volume_audible lyrics_bilingual_order lyrics_inline_time_tags lyrics_character_timing lyrics_time_limits gb18030_text decomposed_tags decomposed_song_text tag_trailing_high_byte id3v1_truncated_title incomplete_utf8_tail controls_centered volume_mute playback_error_notice restored_track_info song_search_during_scan song_search_incremental sort_playlist_by_title song_titles_scanned_in_place song_row_text song_row_baseline library_title_order log_file_unwritable database_unreadable_notice playlist_table_unreadable playlist_read_failure playlist_edit_read_failure migration_existing_backup migration_rename_failure migration_write_failure invalid_volume_setting large_song_positions playlist_name_retry edit_during_preload auto_advance_keeps_selection song_menu_targets_fixed percent_in_names missing_file_clears_previous_song deleted_library_song_not_restored finish_after_removing_only_song last_playlist_kept low_sample_rate_playback channel_counts read_error_after_buffered_audio read_error_while_paused read_error_cleared_by_seek huge_duration_progress_range flac_frame_with_absurd_rate mid_stream_large_rate_change mp4_timestamp_overflow queue_path_snapshot folder_scope)
        if(WIN32)
            set(test_log -o "${case}.qtlog.txt,txt" -o -,txt)
        endif()
        add_test(NAME ${case} COMMAND playback_tests ${case} ${test_log})
        set_tests_properties(${case} PROPERTIES TIMEOUT 15 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;SDL_AUDIODRIVER=dummy")
    endforeach()
    set_tests_properties(remove_song folder_offline latin_tags legacy_tags_rescanned PROPERTIES TIMEOUT 35)
    # 离屏平台的屏幕宽 800，放大后只剩 533，用来模拟窄屏幕。
    set_tests_properties(lyrics_small_screen PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;SDL_AUDIODRIVER=dummy;QT_SCALE_FACTOR=1.5")
endif()