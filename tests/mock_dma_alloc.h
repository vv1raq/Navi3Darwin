#pragma once
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#define mock_page_alloc(size) _aligned_malloc((size), 4096)
#define mock_page_free _aligned_free
#else
#define mock_page_alloc(size) aligned_alloc(4096, (size))
#define mock_page_free free
#endif
