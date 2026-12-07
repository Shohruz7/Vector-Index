if(EXISTS "/Users/shohruz/dev/Vector-Index/build/release/vindex_tests")
  if(NOT EXISTS "/Users/shohruz/dev/Vector-Index/build/release/vindex_tests_74785a0e_tests.cmake" OR
     NOT "/Users/shohruz/dev/Vector-Index/build/release/vindex_tests_74785a0e_tests.cmake" IS_NEWER_THAN "/Users/shohruz/dev/Vector-Index/build/release/vindex_tests" OR
     NOT "/Users/shohruz/dev/Vector-Index/build/release/vindex_tests_74785a0e_tests.cmake" IS_NEWER_THAN "${CMAKE_CURRENT_LIST_FILE}")
    include("/Users/shohruz/dev/Vector-Index/build/release/vindex_tests_74785a0e_discovery.cmake")
  endif()
endif()
if(EXISTS "/Users/shohruz/dev/Vector-Index/build/release/vindex_tests_74785a0e_tests.cmake")
  include("/Users/shohruz/dev/Vector-Index/build/release/vindex_tests_74785a0e_tests.cmake")
else()
  add_test(vindex_tests_NOT_BUILT vindex_tests_NOT_BUILT)
endif()
