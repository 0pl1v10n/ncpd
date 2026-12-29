#pragma once

#include <glib.h>

/* Read an NCPD_<suffix> environment override, falling back to the former
 * application-name prefix so existing scripts keep working. The frozen
 * legacy spelling lives in cn-legacy.h. Returns a pointer owned by the
 * environment, or NULL. */
const gchar *cn_env_override (const gchar *suffix);

/* Parse a simple INI / key=value file into a hash table of owned strings.
 * Returns NULL when the file cannot be read. Section headers are ignored. */
GHashTable *cn_parse_ini_file (const char *path);

/* Recursively sum the size of regular files below @path. */
guint64 cn_dir_size (const char *path);

/* SHA-256 of a single file, or NULL on error. Caller frees. */
gchar *cn_sha256_file (const char *path);

/* Deterministic SHA-256 over the sorted (relative path, file hash) pairs of a
 * directory tree. Caller frees. */
gchar *cn_sha256_dir (const char *path);

/* Writable NCPD data directory. NCPD_DATA_DIR overrides the default
 * ~/.local/share/ncpd. */
gchar *cn_data_dir (void);

/* Path below the NCPD data directory (or the data directory itself when
 * @subdir is NULL/empty). Caller frees. */
gchar *cn_data_subdir (const gchar *subdir);

/* Write @data atomically by writing a sibling temporary file and renaming it
 * over @path. Parent directories are created as needed. */
gboolean cn_write_file_atomic (const gchar *path,
                               const gchar *data,
                               gsize length,
                               GError **error);

/* Recursively copy @source to @dest. Regular files are copied with their
 * contents, directories created, and symlinks recreated. @dest must not
 * already exist. */
gboolean cn_copy_tree (const gchar *source,
                       const gchar *dest,
                       GError **error);
