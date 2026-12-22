/*
 * ARSH SSD RECOVERY PRO - native recovery engine, C ABI.
 *
 * Conventions
 *  - All strings are UTF-8, NUL-terminated.
 *  - Functions return ARSH_OK (0) or a negative ARSH_E_* code.
 *  - char** outputs are allocated by the engine; release with arsh_free().
 *    Error details are returned as JSON {"code":..,"error":".."} through the
 *    same out pointer when a call fails.
 *  - Callbacks run on the calling thread. A progress callback returning 0
 *    requests cancellation (or pause, for imaging).
 *  - Sources are opened strictly read-only. The engine has no code path that
 *    writes to a source device or image.
 */
#ifndef ARSH_ENGINE_H
#define ARSH_ENGINE_H

#include <stdint.h>

#ifdef _WIN32
#define ARSH_CALL __cdecl
#ifdef ARSH_ENGINE_BUILD
#define ARSH_API __declspec(dllexport)
#else
#define ARSH_API __declspec(dllimport)
#endif
#else
#define ARSH_CALL
#define ARSH_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define ARSH_OK 0
#define ARSH_E_INVALID_ARG (-1)
#define ARSH_E_IO (-2)
#define ARSH_E_DEVICE_REMOVED (-3)
#define ARSH_E_PARSE (-4)
#define ARSH_E_CANCELLED (-5)
#define ARSH_E_ACCESS_DENIED (-6)
#define ARSH_E_SAME_DISK (-7)
#define ARSH_E_CONSENT_REQUIRED (-8)
#define ARSH_E_EXISTS (-9)
#define ARSH_E_INTERNAL (-99)

/* arsh_open flags */
#define ARSH_OPEN_CONSENT_GIVEN 0x1u /* required for raw disks / volumes */

/* arsh_fs_scan flags */
#define ARSH_SCAN_DELETED_ONLY 0x1u
#define ARSH_SCAN_QUICK_VERIFY 0x2u  /* check header / zero-fill of deleted files */

typedef struct arsh_source arsh_source;
typedef struct arsh_scan arsh_scan;

typedef int(ARSH_CALL* arsh_progress_cb)(void* user, uint64_t done, uint64_t total);
typedef void(ARSH_CALL* arsh_item_cb)(void* user, const char* json);

ARSH_API const char* ARSH_CALL arsh_version(void);
ARSH_API void ARSH_CALL arsh_free(char* p);

/* Disk enumeration: JSON array of disks with volumes. */
ARSH_API int ARSH_CALL arsh_list_disks(char** out_json);

/* Opens a disk (\\.\PhysicalDriveN), volume (\\.\E:) or image file read-only. */
ARSH_API int ARSH_CALL arsh_open(const char* path, uint32_t flags, arsh_source** out, char** err_json);
ARSH_API void ARSH_CALL arsh_close(arsh_source* src);

/* Size, sector sizes, partition table and detected filesystems. */
ARSH_API int ARSH_CALL arsh_source_info(arsh_source* src, char** out_json);

/* Lost partition search over [start, end) of the source (end 0 = whole source).
 * Returns {"partitions":[{offset,length,fs,label,found_by,in_table,table_index,
 * overlaps_table,truncated,evidence}],"cancelled":bool}. Read-only. */
ARSH_API int ARSH_CALL arsh_find_partitions(arsh_source* src, uint64_t start, uint64_t end, arsh_progress_cb progress,
                                            void* user, char** out_json);

/* Reads raw bytes (preview of carved files). len <= 16 MiB. */
ARSH_API int ARSH_CALL arsh_read(arsh_source* src, uint64_t offset, void* buf, uint32_t len, uint32_t* out_read);

/* Filesystem (Quick) scan of the volume at [volume_offset, +volume_length).
 * Each entry is delivered to on_item as JSON with an "index" usable below. */
ARSH_API int ARSH_CALL arsh_fs_scan(arsh_source* src, uint64_t volume_offset, uint64_t volume_length, uint32_t flags,
                                    arsh_progress_cb progress, arsh_item_cb on_item, void* user, arsh_scan** out_scan,
                                    char** out_summary_json);
ARSH_API void ARSH_CALL arsh_scan_free(arsh_scan* scan);
ARSH_API int ARSH_CALL arsh_fs_verify(arsh_scan* scan, uint64_t index, int deep, char** out_json);
ARSH_API int ARSH_CALL arsh_fs_read(arsh_scan* scan, uint64_t index, uint64_t offset, void* buf, uint32_t len,
                                    uint32_t* out_read);
ARSH_API int ARSH_CALL arsh_fs_recover(arsh_scan* scan, uint64_t index, const char* dest_dir, const char* file_name,
                                       arsh_progress_cb progress, void* user, char** out_json);

/* Deep scan (file carving). options_json: {"start":0,"end":0,"types":"jpg,png","text":false,
 * "alignment":512}. Found files are delivered to on_item. */
ARSH_API int ARSH_CALL arsh_carve(arsh_source* src, const char* options_json, arsh_progress_cb progress,
                                  arsh_item_cb on_item, void* user, char** out_summary_json);
ARSH_API int ARSH_CALL arsh_carve_recover(arsh_source* src, uint64_t offset, uint64_t length, const char* type_ext,
                                          const char* dest_dir, const char* file_name, arsh_progress_cb progress,
                                          void* user, char** out_json);

/* Destination safety: returns ARSH_E_SAME_DISK when dest_dir is on the source disk. */
ARSH_API int ARSH_CALL arsh_check_destination(arsh_source* src, const char* dest_dir, char** out_json);

/* Disk imaging. options_json: {"block_size":1048576,"retries":1,"resume":true} */
ARSH_API int ARSH_CALL arsh_image_create(arsh_source* src, const char* image_path, const char* options_json,
                                         arsh_progress_cb progress, void* user, char** out_json);
ARSH_API int ARSH_CALL arsh_image_verify(const char* image_path, arsh_progress_cb progress, void* user, char** out_json);

/* Validates any file on disk (e.g. a previously recovered file). */
ARSH_API int ARSH_CALL arsh_validate_file(const char* path, char** out_json);

#ifdef __cplusplus
}
#endif
#endif
