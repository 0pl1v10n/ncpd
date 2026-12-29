#pragma once

#include <glib.h>

/* Per-mod notes and file overrides.
 *
 * Stored as JSON (schema v1) at ~/.local/share/ncpd/mod-notes.json, keyed by
 * mod key/folder name. Each entry carries a free-text note and a list of
 * deployment-relative files to exclude from that mod's deployment plan
 * (user-managed replacements NCPD must never overwrite). Exclusions are
 * normalised through the canonical filemap and applied by
 * cn_install_plan_ex(). */

typedef struct
{
  gchar *key;
  gchar *note;
  GPtrArray *excluded_files; /* canonical deployment-relative paths */
} CnModNotesEntry;

typedef struct
{
  GPtrArray *entries; /* CnModNotesEntry * */
} CnModNotes;

gchar *cn_mod_notes_default_path (void);

CnModNotes *cn_mod_notes_load (const gchar *path, GError **error);
CnModNotes *cn_mod_notes_load_default (GError **error);
gboolean cn_mod_notes_save (CnModNotes *notes, const gchar *path,
                            GError **error);
gboolean cn_mod_notes_save_default (CnModNotes *notes, GError **error);
void cn_mod_notes_free (CnModNotes *notes);
void cn_mod_notes_entry_free (CnModNotesEntry *entry);

CnModNotesEntry *cn_mod_notes_find (CnModNotes *notes, const gchar *key);

/* Create-or-update the entry for @key. Passing NULL text clears the note. */
CnModNotesEntry *cn_mod_notes_set_note (CnModNotes *notes,
                                        const gchar *key,
                                        const gchar *note);

/* Normalise @relative through the filemap and add/remove it from the
 * entry's exclusion list. Traversal paths are rejected. */
gboolean cn_mod_notes_set_excluded (CnModNotes *notes,
                                    const gchar *key,
                                    const gchar *relative,
                                    gboolean excluded,
                                    GError **error);

/* Canonical excluded relatives for @key from @notes (owned array). */
GPtrArray *cn_mod_notes_excluded_for (CnModNotes *notes, const gchar *key);

/* Convenience: load the default document and return the exclusions. */
GPtrArray *cn_mod_notes_excluded_for_key (const gchar *key);
