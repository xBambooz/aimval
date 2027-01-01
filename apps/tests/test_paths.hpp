#pragma once
// Force-included in test targets. The paths live in test_paths.cpp alone, so every other test object is
// identical in each checkout and the compiler cache can share it.
extern const char* const av_test_source_root;
extern const char* const av_test_scratch;
extern const char* const av_test_upstream;
#define AV_TEST_SOURCE_ROOT av_test_source_root
#define AV_TEST_SOURCE av_test_source_root
#define AV_TEST_SCRATCH av_test_scratch
#define AV_UPSTREAM_DIR av_test_upstream
