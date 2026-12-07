include_guard(GLOBAL)

option(FIDX_ENABLE_CF_CTEST "Label the existing fidx DST cases for local CF selection" OFF)

function(_fidx_cf_label_dst)
    if(NOT BUILD_TESTING)
        return()
    endif()

    get_property(tests DIRECTORY PROPERTY TESTS)
    set(found FALSE)
    foreach(test_name IN LISTS tests)
        get_property(labels TEST "${test_name}" PROPERTY LABELS)
        if("dst" IN_LIST labels)
            set(found TRUE)
            if(NOT "fidx-cf" IN_LIST labels)
                set_property(TEST "${test_name}" APPEND PROPERTY LABELS fidx-cf)
            endif()
        endif()
    endforeach()
    if(NOT found)
        message(FATAL_ERROR "fidx CF adapter found no CTest cases labeled 'dst' in this directory")
    endif()
endfunction()

# project() can inject this module before the product creates its seeded tests.
if(FIDX_ENABLE_CF_CTEST)
    cmake_language(DEFER CALL _fidx_cf_label_dst)
endif()
