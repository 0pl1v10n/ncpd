#include "cn-profiles.h"

#include "cn-util.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>

static GPtrArray *
array_new (void)
{
  return g_ptr_array_new_with_free_func (g_free);
}

static void
array_add (GPtrArray *array, const gchar *value)
{
  if (array == NULL || value == NULL || *value == '\0')
    return;

  for (guint i = 0; i < array->len; i++)
    {
      if (g_strcmp0 (g_ptr_array_index (array, i), value) == 0)
        return;
    }

  g_ptr_array_add (array, g_strdup (value));
}

static GPtrArray *
array_clone (GPtrArray *source)
{
  GPtrArray *result = array_new ();

  for (guint i = 0; source != NULL && i < source->len; i++)
    array_add (result, g_ptr_array_index (source, i));

  return result;
}

gchar *
cn_profiles_default_path (void)
{
  const gchar *override = cn_env_override ("PROFILES_FILE");

  if (override != NULL && *override != '\0')
    return g_strdup (override);

  return cn_data_subdir ("profiles.json");
}

gboolean
cn_profile_valid_id (const gchar *id)
{
  if (id == NULL || *id == '\0')
    return FALSE;

  if (!g_ascii_isalnum (id[0]))
    return FALSE;

  for (const gchar *p = id; *p != '\0'; p++)
    {
      if (!g_ascii_isalnum (*p) && *p != '-' && *p != '_')
        return FALSE;
    }

  return TRUE;
}

gchar *
cn_profile_slugify (const gchar *name)
{
  if (name == NULL || *name == '\0')
    return g_strdup ("profile");

  GString *out = g_string_new (NULL);
  gboolean last_dash = TRUE; /* trims leading separators */

  for (const gchar *p = name; *p != '\0'; p++)
    {
      if (g_ascii_isalnum (*p))
        {
          g_string_append_c (out, g_ascii_tolower (*p));
          last_dash = FALSE;
        }
      else if (!last_dash)
        {
          g_string_append_c (out, '-');
          last_dash = TRUE;
        }
    }

  while (out->len > 0 && out->str[out->len - 1] == '-')
    g_string_truncate (out, out->len - 1);

  if (out->len == 0)
    {
      g_string_free (out, TRUE);
      return g_strdup ("profile");
    }

  return g_string_free (out, FALSE);
}

void
cn_profile_free (CnProfile *profile)
{
  if (profile == NULL)
    return;

  g_free (profile->id);
  g_free (profile->name);
  g_free (profile->playstyle_id);
  g_ptr_array_unref (profile->groups);
  g_ptr_array_unref (profile->enabled_mods);
  g_ptr_array_unref (profile->disabled_mods);
  g_ptr_array_unref (profile->load_order);
  g_free (profile);
}

static CnProfile *
profile_new (const gchar *id, const gchar *name)
{
  CnProfile *profile = g_new0 (CnProfile, 1);
  profile->id = g_strdup (id);
  profile->name = g_strdup (name != NULL && *name != '\0' ? name : id);
  profile->playstyle_id = g_strdup ("");
  profile->groups = array_new ();
  profile->enabled_mods = array_new ();
  profile->disabled_mods = array_new ();
  profile->load_order = array_new ();
  gint64 now = (gint64) g_get_real_time () / 1000000;
  profile->created_at = now;
  profile->updated_at = now;
  return profile;
}

CnProfile *
cn_profile_from_selection (const gchar *id,
                           const gchar *name,
                           CnSelection *selection)
{
  gchar *resolved_id = NULL;

  if (id != NULL && *id != '\0')
    resolved_id = g_strdup (id);
  else
    resolved_id = cn_profile_slugify (name != NULL ? name : "profile");

  CnProfile *profile = profile_new (resolved_id, name);
  g_free (resolved_id);

  if (selection != NULL)
    {
      g_free (profile->playstyle_id);
      profile->playstyle_id = g_strdup (
        selection->playstyle_id != NULL ? selection->playstyle_id : "");

      g_ptr_array_unref (profile->groups);
      g_ptr_array_unref (profile->enabled_mods);
      g_ptr_array_unref (profile->disabled_mods);
      g_ptr_array_unref (profile->load_order);

      profile->groups = array_clone (selection->groups);
      profile->enabled_mods = array_clone (selection->enabled_mods);
      profile->disabled_mods = array_clone (selection->disabled_mods);
      profile->load_order = array_clone (selection->load_order);
    }

  return profile;
}

CnSelection *
cn_profile_to_selection (CnProfile *profile)
{
  CnSelection *selection = cn_selection_new ();

  if (profile == NULL)
    return selection;

  g_free (selection->playstyle_id);
  selection->playstyle_id = g_strdup (
    profile->playstyle_id != NULL ? profile->playstyle_id : "");

  g_ptr_array_unref (selection->groups);
  g_ptr_array_unref (selection->enabled_mods);
  g_ptr_array_unref (selection->disabled_mods);
  g_ptr_array_unref (selection->load_order);

  selection->groups = array_clone (profile->groups);
  selection->enabled_mods = array_clone (profile->enabled_mods);
  selection->disabled_mods = array_clone (profile->disabled_mods);
  selection->load_order = array_clone (profile->load_order);

  return selection;
}

static CnProfiles *
profiles_new (void)
{
  CnProfiles *db = g_new0 (CnProfiles, 1);
  db->profiles = g_ptr_array_new_with_free_func (
    (GDestroyNotify) cn_profile_free);
  return db;
}

void
cn_profiles_free (CnProfiles *db)
{
  if (db == NULL)
    return;

  g_ptr_array_unref (db->profiles);
  g_free (db->active_id);
  g_free (db);
}

CnProfile *
cn_profiles_find (CnProfiles *db, const gchar *id)
{
  if (db == NULL || id == NULL)
    return NULL;

  for (guint i = 0; i < db->profiles->len; i++)
    {
      CnProfile *candidate = g_ptr_array_index (db->profiles, i);

      if (g_strcmp0 (candidate->id, id) == 0)
        return candidate;
    }

  return NULL;
}

CnProfile *
cn_profiles_active (CnProfiles *db)
{
  CnProfile *active = cn_profiles_find (db, db != NULL ? db->active_id : NULL);

  if (active != NULL)
    return active;

  if (db != NULL && db->profiles->len > 0)
    return g_ptr_array_index (db->profiles, 0);

  return NULL;
}

void
cn_profiles_upsert (CnProfiles *db, CnProfile *profile)
{
  if (db == NULL || profile == NULL || !cn_profile_valid_id (profile->id))
    return;

  CnProfile *existing = cn_profiles_find (db, profile->id);

  if (existing != NULL)
    {
      guint index = 0;

      for (guint i = 0; i < db->profiles->len; i++)
        {
          if (g_ptr_array_index (db->profiles, i) == existing)
            {
              index = i;
              break;
            }
        }

      g_ptr_array_remove_index (db->profiles, index);
    }

  /* Store a deep copy so the caller keeps ownership of @profile. */
  CnProfile *copy = profile_new (profile->id, profile->name);
  g_free (copy->playstyle_id);
  copy->playstyle_id = g_strdup (profile->playstyle_id);
  copy->built_in = profile->built_in;
  copy->created_at = profile->created_at;
  copy->updated_at = (gint64) g_get_real_time () / 1000000;

  g_ptr_array_unref (copy->groups);
  g_ptr_array_unref (copy->enabled_mods);
  g_ptr_array_unref (copy->disabled_mods);
  g_ptr_array_unref (copy->load_order);
  copy->groups = array_clone (profile->groups);
  copy->enabled_mods = array_clone (profile->enabled_mods);
  copy->disabled_mods = array_clone (profile->disabled_mods);
  copy->load_order = array_clone (profile->load_order);

  g_ptr_array_add (db->profiles, copy);

  if (db->active_id == NULL || *db->active_id == '\0')
    {
      g_free (db->active_id);
      db->active_id = g_strdup (profile->id);
    }
}

gboolean
cn_profiles_remove (CnProfiles *db, const gchar *id)
{
  if (db == NULL || id == NULL)
    return FALSE;

  for (guint i = 0; i < db->profiles->len; i++)
    {
      CnProfile *candidate = g_ptr_array_index (db->profiles, i);

      if (g_strcmp0 (candidate->id, id) != 0)
        continue;

      if (candidate->built_in)
        return FALSE;

      gboolean was_active = g_strcmp0 (db->active_id, id) == 0;
      g_ptr_array_remove_index (db->profiles, i);

      if (was_active)
        {
          g_free (db->active_id);
          db->active_id = db->profiles->len > 0
                            ? g_strdup (((CnProfile *)
                                           g_ptr_array_index (db->profiles, 0))
                                          ->id)
                            : NULL;
        }

      return TRUE;
    }

  return FALSE;
}

gboolean
cn_profiles_set_active (CnProfiles *db, const gchar *id)
{
  if (cn_profiles_find (db, id) == NULL)
    return FALSE;

  g_free (db->active_id);
  db->active_id = g_strdup (id);
  return TRUE;
}

guint
cn_profiles_ensure_playstyles (CnProfiles *db, CnPack *pack)
{
  if (db == NULL || pack == NULL)
    return 0;

  guint created = 0;

  for (guint i = 0; i < pack->playstyles->len; i++)
    {
      CnPackPlaystyle *style = g_ptr_array_index (pack->playstyles, i);
      gchar *slug = cn_profile_slugify (style->id);
      gchar *id = g_strdup_printf ("playstyle-%s", slug);
      g_free (slug);

      if (cn_profiles_find (db, id) == NULL)
        {
          CnSelection *selection = cn_selection_for_playstyle (pack, style->id);
          CnProfile *profile = cn_profile_from_selection (id, style->name,
                                                          selection);
          profile->built_in = TRUE;
          cn_profiles_upsert (db, profile);
          cn_profile_free (profile);
          cn_selection_free (selection);
          created++;
        }

      g_free (id);
    }

  return created;
}

/* ------------------------------------------------------------------------- */
/* JSON                                                                      */
/* ------------------------------------------------------------------------- */

static GPtrArray *
parse_string_array (JsonArray *array)
{
  GPtrArray *result = array_new ();

  if (array == NULL)
    return result;

  for (guint i = 0; i < json_array_get_length (array); i++)
    {
      const gchar *value = json_array_get_string_element (array, i);

      if (value != NULL)
        array_add (result, value);
    }

  return result;
}

static GPtrArray *
object_string_array (JsonObject *object, const gchar *member)
{
  JsonNode *node = object != NULL ? json_object_get_member (object, member)
                                  : NULL;

  if (node == NULL || !JSON_NODE_HOLDS_ARRAY (node))
    return array_new ();

  return parse_string_array (json_node_get_array (node));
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

static gint64
object_int (JsonObject *object, const gchar *member)
{
  JsonNode *node = object != NULL ? json_object_get_member (object, member)
                                  : NULL;

  if (node != NULL && JSON_NODE_HOLDS_VALUE (node) &&
      json_node_get_value_type (node) == G_TYPE_INT64)
    return json_node_get_int (node);

  return 0;
}

static CnProfile *
profile_from_object (JsonObject *object)
{
  gchar *id = object_string (object, "id", NULL);

  if (!cn_profile_valid_id (id))
    {
      g_free (id);
      return NULL;
    }

  CnProfile *profile = profile_new (id, object_string (object, "name", id));
  g_free (id);

  g_free (profile->playstyle_id);
  profile->playstyle_id = object_string (object, "playstyle", "");

  g_ptr_array_unref (profile->groups);
  g_ptr_array_unref (profile->enabled_mods);
  g_ptr_array_unref (profile->disabled_mods);
  g_ptr_array_unref (profile->load_order);

  profile->groups = object_string_array (object, "groups");
  profile->enabled_mods = object_string_array (object, "enabled_mods");
  profile->disabled_mods = object_string_array (object, "disabled_mods");
  profile->load_order = object_string_array (object, "load_order");

  JsonNode *built_in = json_object_get_member (object, "built_in");
  profile->built_in = built_in != NULL && JSON_NODE_HOLDS_VALUE (built_in) &&
                      json_node_get_value_type (built_in) == G_TYPE_BOOLEAN &&
                      json_node_get_boolean (built_in);

  profile->created_at = object_int (object, "created_at");
  profile->updated_at = object_int (object, "updated_at");

  if (profile->created_at == 0)
    profile->created_at = profile->updated_at;

  return profile;
}

static CnProfiles *
profiles_from_legacy_object (JsonObject *object)
{
  CnProfiles *db = profiles_new ();

  gchar *playstyle = object_string (object, "playstyle", "");
  const gchar *name = playstyle != NULL && *playstyle != '\0' ? playstyle
                                                              : "Default";
  gchar *slug = cn_profile_slugify (name);
  gchar *id = g_strdup_printf ("playstyle-%s", slug);
  g_free (slug);

  /* A legacy user selection is a user profile, not a built-in playstyle
   * default, even when it has no playstyle id. */
  CnProfile *profile = profile_new (id, name);
  g_free (profile->playstyle_id);
  profile->playstyle_id = g_strdup (playstyle);
  g_free (playstyle);
  g_free (id);

  g_ptr_array_unref (profile->groups);
  g_ptr_array_unref (profile->enabled_mods);
  g_ptr_array_unref (profile->disabled_mods);
  g_ptr_array_unref (profile->load_order);
  profile->groups = object_string_array (object, "groups");
  profile->enabled_mods = object_string_array (object, "enabled_mods");
  profile->disabled_mods = object_string_array (object, "disabled_mods");
  profile->load_order = object_string_array (object, "load_order");

  g_ptr_array_add (db->profiles, profile);
  db->active_id = g_strdup (profile->id);
  return db;
}

CnProfiles *
cn_profiles_load (const gchar *path, GError **error)
{
  if (path == NULL || !g_file_test (path, G_FILE_TEST_IS_REGULAR))
    return profiles_new ();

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
                           "Profile database is not a JSON object");
      return NULL;
    }

  JsonObject *object = json_node_get_object (root);
  CnProfiles *db = NULL;

  if (json_object_has_member (object, "profiles"))
    {
      db = profiles_new ();
      JsonNode *node = json_object_get_member (object, "profiles");

      if (node != NULL && JSON_NODE_HOLDS_ARRAY (node))
        {
          JsonArray *array = json_node_get_array (node);

          for (guint i = 0; i < json_array_get_length (array); i++)
            {
              JsonNode *entry = json_array_get_element (array, i);

              if (entry == NULL || !JSON_NODE_HOLDS_OBJECT (entry))
                continue;

              CnProfile *profile = profile_from_object (
                json_node_get_object (entry));

              if (profile != NULL)
                g_ptr_array_add (db->profiles, profile);
            }
        }

      db->active_id = object_string (object, "active_profile", NULL);

      if (db->active_id != NULL && *db->active_id == '\0')
        {
          g_free (db->active_id);
          db->active_id = NULL;
        }

      if (cn_profiles_find (db, db->active_id) == NULL &&
          db->profiles->len > 0)
        {
          g_free (db->active_id);
          db->active_id = g_strdup (
            ((CnProfile *) g_ptr_array_index (db->profiles, 0))->id);
        }
    }
  else
    {
      db = profiles_from_legacy_object (object);
    }

  g_object_unref (parser);
  return db;
}

CnProfiles *
cn_profiles_load_default (GError **error)
{
  gchar *path = cn_profiles_default_path ();
  CnProfiles *db = cn_profiles_load (path, error);
  g_free (path);
  return db;
}

static void
builder_add_profile (JsonBuilder *builder, CnProfile *profile)
{
  json_builder_begin_object (builder);

  json_builder_set_member_name (builder, "id");
  json_builder_add_string_value (builder, profile->id);
  json_builder_set_member_name (builder, "name");
  json_builder_add_string_value (builder,
                                 profile->name != NULL ? profile->name
                                                       : profile->id);
  json_builder_set_member_name (builder, "playstyle");
  json_builder_add_string_value (
    builder, profile->playstyle_id != NULL ? profile->playstyle_id : "");
  json_builder_set_member_name (builder, "built_in");
  json_builder_add_boolean_value (builder, profile->built_in);
  json_builder_set_member_name (builder, "created_at");
  json_builder_add_int_value (builder, profile->created_at);
  json_builder_set_member_name (builder, "updated_at");
  json_builder_add_int_value (builder, profile->updated_at);

  const gchar *members[] = { "groups", "enabled_mods", "disabled_mods",
                             "load_order", NULL };
  GPtrArray *arrays[] = { profile->groups, profile->enabled_mods,
                          profile->disabled_mods, profile->load_order };

  for (guint i = 0; members[i] != NULL; i++)
    {
      json_builder_set_member_name (builder, members[i]);
      json_builder_begin_array (builder);

      for (guint k = 0; k < arrays[i]->len; k++)
        json_builder_add_string_value (builder,
                                       g_ptr_array_index (arrays[i], k));

      json_builder_end_array (builder);
    }

  json_builder_end_object (builder);
}

gboolean
cn_profiles_save (CnProfiles *db, const gchar *path, GError **error)
{
  if (db == NULL || path == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Profile database or path is not set");
      return FALSE;
    }

  JsonBuilder *builder = json_builder_new ();
  json_builder_begin_object (builder);
  json_builder_set_member_name (builder, "schema_version");
  json_builder_add_int_value (builder, 2);
  json_builder_set_member_name (builder, "active_profile");

  CnProfile *active = cn_profiles_active (db);
  json_builder_add_string_value (builder, active != NULL ? active->id : "");

  json_builder_set_member_name (builder, "profiles");
  json_builder_begin_array (builder);

  for (guint i = 0; i < db->profiles->len; i++)
    builder_add_profile (builder, g_ptr_array_index (db->profiles, i));

  json_builder_end_array (builder);
  json_builder_end_object (builder);

  JsonNode *root = json_builder_get_root (builder);
  JsonGenerator *generator = json_generator_new ();
  json_generator_set_root (generator, root);
  json_generator_set_pretty (generator, TRUE);

  gsize length = 0;
  gchar *contents = json_generator_to_data (generator, &length);
  gboolean ok = contents != NULL;

  if (ok)
    ok = cn_write_file_atomic (path, contents, length, error);

  g_free (contents);
  g_object_unref (generator);
  json_node_free (root);
  g_object_unref (builder);
  return ok;
}

gboolean
cn_profiles_save_default (CnProfiles *db, GError **error)
{
  gchar *path = cn_profiles_default_path ();
  gboolean ok = cn_profiles_save (db, path, error);
  g_free (path);
  return ok;
}
