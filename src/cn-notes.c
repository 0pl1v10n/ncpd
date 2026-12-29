#include "cn-notes.h"

#include "cn-filemap.h"
#include "cn-util.h"

#include <json-glib/json-glib.h>
#include <string.h>

static GPtrArray *
array_new (void)
{
  return g_ptr_array_new_with_free_func (g_free);
}

static gboolean
array_contains (GPtrArray *array, const gchar *value)
{
  for (guint i = 0; array != NULL && i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        return TRUE;
    }

  return FALSE;
}

static void
array_add (GPtrArray *array, const gchar *value)
{
  if (value != NULL && *value != '\0' && !array_contains (array, value))
    g_ptr_array_add (array, g_strdup (value));
}

gchar *
cn_mod_notes_default_path (void)
{
  const gchar *override = cn_env_override ("MOD_NOTES_FILE");

  if (override != NULL && *override != '\0')
    return g_strdup (override);

  return cn_data_subdir ("mod-notes.json");
}

void
cn_mod_notes_entry_free (CnModNotesEntry *entry)
{
  if (entry == NULL)
    return;

  g_free (entry->key);
  g_free (entry->note);
  g_ptr_array_unref (entry->excluded_files);
  g_free (entry);
}

void
cn_mod_notes_free (CnModNotes *notes)
{
  if (notes == NULL)
    return;

  g_ptr_array_unref (notes->entries);
  g_free (notes);
}

static CnModNotes *
notes_new (void)
{
  CnModNotes *notes = g_new0 (CnModNotes, 1);
  notes->entries = g_ptr_array_new_with_free_func (
    (GDestroyNotify) cn_mod_notes_entry_free);
  return notes;
}

static CnModNotesEntry *
entry_new (const gchar *key)
{
  CnModNotesEntry *entry = g_new0 (CnModNotesEntry, 1);
  entry->key = g_strdup (key);
  entry->note = g_strdup ("");
  entry->excluded_files = array_new ();
  return entry;
}

CnModNotesEntry *
cn_mod_notes_find (CnModNotes *notes, const gchar *key)
{
  if (notes == NULL || key == NULL)
    return NULL;

  for (guint i = 0; i < notes->entries->len; i++)
    {
      CnModNotesEntry *entry = g_ptr_array_index (notes->entries, i);

      if (g_strcmp0 (entry->key, key) == 0)
        return entry;
    }

  return NULL;
}

static CnModNotesEntry *
entry_for (CnModNotes *notes, const gchar *key)
{
  CnModNotesEntry *entry = cn_mod_notes_find (notes, key);

  if (entry != NULL)
    return entry;

  entry = entry_new (key);
  g_ptr_array_add (notes->entries, entry);
  return entry;
}

CnModNotesEntry *
cn_mod_notes_set_note (CnModNotes *notes, const gchar *key, const gchar *note)
{
  if (notes == NULL || key == NULL || *key == '\0')
    return NULL;

  CnModNotesEntry *entry = entry_for (notes, key);
  g_free (entry->note);
  entry->note = g_strdup (note != NULL ? note : "");
  return entry;
}

static gchar *
normalise_excluded (const gchar *relative)
{
  if (relative == NULL || *relative == '\0' ||
      g_path_is_absolute (relative))
    return NULL;

  gchar *mapped = cn_filemap_map_relative (relative);

  if (mapped != NULL)
    return mapped;

  /* Paths the filemap does not route (for example a doc the user wants
   * tracked anyway) are stored lowercased without traversal segments. */
  gchar *copy = g_strdup (relative);
  g_strdelimit (copy, "\\", '/');
  gchar *lower = g_ascii_strdown (copy, -1);
  g_free (copy);

  if (strstr (lower, "..") != NULL)
    {
      g_free (lower);
      return NULL;
    }

  return lower;
}

gboolean
cn_mod_notes_set_excluded (CnModNotes *notes,
                           const gchar *key,
                           const gchar *relative,
                           gboolean excluded,
                           GError **error)
{
  if (notes == NULL || key == NULL || *key == '\0')
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "A mod key is required");
      return FALSE;
    }

  gchar *normalised = normalise_excluded (relative);

  if (normalised == NULL)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "Excluded path '%s' is unsafe", relative != NULL ? relative
                                                                   : "");
      return FALSE;
    }

  CnModNotesEntry *entry = entry_for (notes, key);

  if (excluded)
    array_add (entry->excluded_files, normalised);
  else
    {
      for (guint i = 0; i < entry->excluded_files->len; i++)
        {
          if (g_strcmp0 (g_ptr_array_index (entry->excluded_files, i),
                         normalised) == 0)
            {
              g_ptr_array_remove_index (entry->excluded_files, i);
              break;
            }
        }
    }

  g_free (normalised);
  return TRUE;
}

GPtrArray *
cn_mod_notes_excluded_for (CnModNotes *notes, const gchar *key)
{
  GPtrArray *result = array_new ();
  CnModNotesEntry *entry = cn_mod_notes_find (notes, key);

  if (entry != NULL)
    {
      for (guint i = 0; i < entry->excluded_files->len; i++)
        array_add (result, g_ptr_array_index (entry->excluded_files, i));
    }

  return result;
}

GPtrArray *
cn_mod_notes_excluded_for_key (const gchar *key)
{
  CnModNotes *notes = cn_mod_notes_load_default (NULL);
  GPtrArray *result = cn_mod_notes_excluded_for (notes, key);
  cn_mod_notes_free (notes);
  return result;
}

static gchar *
object_string (JsonObject *object, const gchar *member, const gchar *fallback)
{
  JsonNode *node = object != NULL ? json_object_get_member (object, member)
                                  : NULL;

  if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_STRING)
    return g_strdup (json_node_get_string (node));

  return g_strdup (fallback != NULL ? fallback : "");
}

CnModNotes *
cn_mod_notes_load (const gchar *path, GError **error)
{
  if (path == NULL || !g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return notes_new ();

  JsonParser *parser = json_parser_new ();
  GError *parse_error = NULL;

  if (!json_parser_load_from_file (parser, path, &parse_error))
    {
      g_propagate_error (error, parse_error);
      g_object_unref (parser);
      return NULL;
    }

  JsonNode *root = json_parser_get_root (parser);

  if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
    {
      g_object_unref (parser);
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "Mod notes document is not a JSON object");
      return NULL;
    }

  CnModNotes *notes = notes_new ();
  JsonObject *object = json_node_get_object (root);
  JsonNode *entries = json_object_get_member (object, "entries");

  if (entries != NULL && JSON_NODE_HOLDS_ARRAY (entries))
    {
      JsonArray *array = json_node_get_array (entries);

      for (guint i = 0; i < json_array_get_length (array); i++)
        {
          JsonObject *entry_obj = json_array_get_object_element (array, i);

          if (entry_obj == NULL)
            continue;

          gchar *key = object_string (entry_obj, "key", NULL);

          if (key == NULL || *key == '\0')
            {
              g_free (key);
              continue;
            }

          CnModNotesEntry *entry = entry_new (key);
          g_free (key);
          g_free (entry->note);
          entry->note = object_string (entry_obj, "note", "");

          JsonNode *files = json_object_get_member (entry_obj,
                                                    "excluded_files");

          if (files != NULL && JSON_NODE_HOLDS_ARRAY (files))
            {
              JsonArray *file_array = json_node_get_array (files);

              for (guint k = 0; k < json_array_get_length (file_array); k++)
                {
                  const gchar *value = json_array_get_string_element (
                    file_array, k);

                  if (value != NULL)
                    array_add (entry->excluded_files, value);
                }
            }

          g_ptr_array_add (notes->entries, entry);
        }
    }

  g_object_unref (parser);
  return notes;
}

CnModNotes *
cn_mod_notes_load_default (GError **error)
{
  gchar *path = cn_mod_notes_default_path ();
  CnModNotes *notes = cn_mod_notes_load (path, error);
  g_free (path);
  return notes;
}

gboolean
cn_mod_notes_save (CnModNotes *notes, const gchar *path, GError **error)
{
  if (notes == NULL || path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Mod notes or path is not set");
      return FALSE;
    }

  JsonBuilder *builder = json_builder_new ();
  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "schema_version");
  json_builder_add_int_value (builder, 1);
  json_builder_set_member_name (builder, "entries");
  json_builder_begin_array (builder);

  for (guint i = 0; i < notes->entries->len; i++)
    {
      CnModNotesEntry *entry = g_ptr_array_index (notes->entries, i);
      json_builder_begin_object (builder);
      json_builder_set_member_name (builder, "key");
      json_builder_add_string_value (builder, entry->key);
      json_builder_set_member_name (builder, "note");
      json_builder_add_string_value (builder,
                                     entry->note != NULL ? entry->note : "");
      json_builder_set_member_name (builder, "excluded_files");
      json_builder_begin_array (builder);

      for (guint k = 0; k < entry->excluded_files->len; k++)
        json_builder_add_string_value (
          builder, g_ptr_array_index (entry->excluded_files, k));

      json_builder_end_array (builder);
      json_builder_end_object (builder);
    }

  json_builder_end_array (builder);
  json_builder_end_object (builder);

  JsonNode *root = json_builder_get_root (builder);
  JsonGenerator *generator = json_generator_new ();
  json_generator_set_root (generator, root);
  json_generator_set_pretty (generator, TRUE);

  gsize length = 0;
  gchar *contents = json_generator_to_data (generator, &length);
  gboolean ok = contents != NULL &&
                cn_write_file_atomic (path, contents, length, error);

  g_free (contents);
  g_object_unref (generator);
  json_node_free (root);
  g_object_unref (builder);
  return ok;
}

gboolean
cn_mod_notes_save_default (CnModNotes *notes, GError **error)
{
  gchar *path = cn_mod_notes_default_path ();
  gboolean ok = cn_mod_notes_save (notes, path, error);
  g_free (path);
  return ok;
}
