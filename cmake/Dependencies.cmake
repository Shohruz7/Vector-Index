# Every dependency is pinned to an exact commit, with its release tag in a comment.
# Add new ones here (with a one-line reason in the PR), never with an unpinned branch.
include(FetchContent)

# GoogleTest: unit tests. (RapidCheck is added in M1, Google Benchmark in M4/M5.)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        b514bdc898e2951020cbdca1304b75f5950d1f59  # v1.15.2
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)
