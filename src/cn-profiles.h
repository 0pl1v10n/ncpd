#pragma once

#include "cn-selection.h"

#include <glib.h>

/* Named deployment profiles.
 *
 * A profile is a versioned, named snapshot of a CnSelection (playstyle,
 * group toggles, per-mod toggles and load order) that can be switched to
 * cleanly. Profiles are persisted as JSON (schema v2) under the NCPD data
 * directory. The legacy single-selection.json format is read transparently:
 * a v1 object with playstyle/groups/enabled_mods/disabled_mods/load_order
 * becomes one profile, so existing users keep their choices. */

typedef struct
{
  gchar *id;              /* stable slug, unique within the database */
  gchar *name;            /* display name */
  gchar *playstyle_id;    /* pack playstyle this profile derives from */
  GPtrArray *groups;      /* enabled optional group ids */
  GPtrArray *enabled_mods;
  GPtrArray *disabled_mods;
  GPtrArray *load_order;  /* mod keys, highest priority first */
  gboolean built_in;      /* generated from a pack playstyle; not deletable */
  gint64 created_at;      /* unix seconds */
  gint64 updated_at;
} CnProfile;

typedef struct
{
  GPtrArray *profiles; /* CnProfile * */
  gchar *active_id;    /* id of the active profile, or NULL */
} CnProfiles;

gchar *cn_profiles_default_path (void);

/* Load the profile database at @path. A missing file yields an empty
 * database. A legacy v1 selection document yields one profile derived from
 * it. Returns NULL and sets @error on a malformed document. */
CnProfiles *cn_profiles_load (const gchar *path, GError **error);
CnProfiles *cn_profiles_load_default (GError **error);

gboolean cn_profiles_save (CnProfiles *db, const gchar *path, GError **error);
gboolean cn_profiles_save_default (CnProfiles *db, GError **error);

void cn_profiles_free (CnProfiles *db);
void cn_profile_free (CnProfile *profile);

/* A valid profile id is a non-empty slug: [a-z0-9] then [a-z0-9-_]. */
gboolean cn_profile_valid_id (const gchar *id);

/* Slugify a display name into a profile id ("My Mods!" -> "my-mods"). */
gchar *cn_profile_slugify (const gchar *name);

CnProfile *cn_profiles_find (CnProfiles *db, const gchar *id);
CnProfile *cn_profiles_active (CnProfiles *db);

/* Insert or replace the profile with the same id. Takes no ownership of
 * @profile. The active id is preserved (or set to @profile when the database
 * was empty). */
void cn_profiles_upsert (CnProfiles *db, CnProfile *profile);

/* Remove a profile. Built-in profiles cannot be removed. Returns FALSE when
 * the profile does not exist or is built-in. Removing the active profile
 * activates the first remaining profile (if any). */
gboolean cn_profiles_remove (CnProfiles *db, const gchar *id);

/* Set the active profile. Returns FALSE for an unknown id. */
gboolean cn_profiles_set_active (CnProfiles *db, const gchar *id);

/* Build a profile from a selection. @id may be NULL, in which case it is
 * slugified from @name. */
CnProfile *cn_profile_from_selection (const gchar *id,
                                      const gchar *name,
                                      CnSelection *selection);
CnSelection *cn_profile_to_selection (CnProfile *profile);

/* Ensure one built-in, non-deletable profile exists per pack playstyle,
 * named after the playstyle and initialised from its defaults. Existing
 * profiles (built-in or user) are never overwritten. Returns the aantal
 * profiles created. */
guint cn_profiles_ensure_playstyles (CnProfiles *db, CnPack *pack);
