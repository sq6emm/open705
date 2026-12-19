/* open705 tools/ref/hfdl: libacars stand-in (see libacars.h) */
#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef uint32_t la_hash_func(void const *key);
typedef bool la_hash_compare_func(void const *key1, void const *key2);
typedef void la_hash_key_destroy_func(void *key);
typedef void la_hash_value_destroy_func(void *data);
typedef struct la_hash la_hash;
