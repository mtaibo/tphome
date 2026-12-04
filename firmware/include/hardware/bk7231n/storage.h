#ifndef BK7231N_STORAGE_H
#define BK7231N_STORAGE_H

#include <stddef.h>
#include <stdint.h>

/* LibreTiny ships the Preferences interface but no implementation, so this is
 * the small part of its API that settings.cpp uses, on FlashDB's key-value store
 * in the "kvs" flash partition. One store for every namespace */
class KvStorage {
  public:
    bool begin(const char* name, bool readOnly = false);
    void end() {}
    bool clear();

    size_t getBytes(const char* key, void* buf, size_t maxLen);
    size_t putBytes(const char* key, const void* value, size_t len);

    bool getBool(const char* key, bool defaultValue = false);
    size_t putBool(const char* key, bool value);
};

#endif // BK7231N_STORAGE_H
