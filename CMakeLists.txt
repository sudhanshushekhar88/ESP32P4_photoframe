cmake_minimum_required(VERSION 3.16)

# ESP-Hosted and Wi-Fi Remote select their compatibility Kconfig files by
# IDF major.minor (for example idf_v5.5 or idf_v6.0). Normalize the variable
# before ESP-IDF parses component Kconfig so a stale or missing shell value
# cannot silently select an invalid co-processor configuration.
if(DEFINED ENV{IDF_PATH})
    set(_idf_version_file "$ENV{IDF_PATH}/tools/cmake/version.cmake")
    if(EXISTS "${_idf_version_file}")
        file(READ "${_idf_version_file}" _idf_version_contents)
        string(REGEX MATCH "set\\(IDF_VERSION_MAJOR ([0-9]+)\\)" _idf_major_match "${_idf_version_contents}")
        set(_idf_major "${CMAKE_MATCH_1}")
        string(REGEX MATCH "set\\(IDF_VERSION_MINOR ([0-9]+)\\)" _idf_minor_match "${_idf_version_contents}")
        set(_idf_minor "${CMAKE_MATCH_1}")
        if(_idf_major AND _idf_minor)
            set(ENV{ESP_IDF_VERSION} "${_idf_major}.${_idf_minor}")
        endif()
    endif()
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(digital_photo_frame_v3)
