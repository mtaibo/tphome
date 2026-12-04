#if defined(DEVICE_HARDWARE_BK7231N)

#include <flashdb.h>
#include "hardware/bk7231n/storage.h"

static struct fdb_kvdb _db;
static bool _ready = false;

bool KvStorage::begin(const char*, bool) {
    if (!_ready) _ready = fdb_kvdb_init(&_db, "tp", "kvs", nullptr, nullptr) == FDB_NO_ERR;
    return _ready;
}

bool KvStorage::clear() {
    return _ready && fdb_kv_set_default(&_db) == FDB_NO_ERR;
}

size_t KvStorage::getBytes(const char* key, void* buf, size_t maxLen) {
    if (!_ready) return 0;
    struct fdb_blob blob;
    return fdb_kv_get_blob(&_db, key, fdb_blob_make(&blob, buf, maxLen));
}

size_t KvStorage::putBytes(const char* key, const void* value, size_t len) {
    if (!_ready) return 0;
    struct fdb_blob blob;
    return fdb_kv_set_blob(&_db, key, fdb_blob_make(&blob, value, len)) == FDB_NO_ERR ? len : 0;
}

bool KvStorage::getBool(const char* key, bool defaultValue) {
    uint8_t value;
    return getBytes(key, &value, 1) == 1 ? value != 0 : defaultValue;
}

size_t KvStorage::putBool(const char* key, bool value) {
    uint8_t byte = value ? 1 : 0;
    return putBytes(key, &byte, 1);
}

#endif // DEVICE_HARDWARE_BK7231N
