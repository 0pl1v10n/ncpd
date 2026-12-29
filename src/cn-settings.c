#include "cn-settings.h"

#include "cn-legacy.h"
#include "cn-util.h"
#include "config.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>

#ifdef HAVE_LIBSECRET
#include <libsecret/secret.h>
#endif

#ifdef HAVE_LIBSECRET
static const SecretSchema cn_api_key_schema = {
  .name = "io.github._0pl1v10n.NCPD.ApiKey",
  .flags = SECRET_SCHEMA_NONE,
  .attributes = {
    { "account", SECRET_SCHEMA_ATTRIBUTE_STRING },
    { NULL, 0 },
  },
};

static const SecretSchema cn_api_key_legacy_schema = {
  .name = CN_LEGACY_API_KEY_SECRET_SCHEMA,
  .flags = SECRET_SCHEMA_NONE,
  .attributes = {
    { "account", SECRET_SCHEMA_ATTRIBUTE_STRING },
    { NULL, 0 },
  },
};
#endif

static gchar *
api_key_lookup_secret (void)
{
#ifdef HAVE_LIBSECRET
  const SecretSchema *schemas[] = {
    &cn_api_key_schema,
    &cn_api_key_legacy_schema,
    NULL
  };

  for (guint i = 0; schemas[i] != NULL; i++)
    {
      GError *error = NULL;
      gchar *value = secret_password_lookup_sync (schemas[i], NULL, &error,
                                                  "account", "api_key", NULL);

      if (error != NULL)
        {
          g_warning ("Cannot read the Nexus API key from the system keyring: %s",
                     error->message);
          g_clear_error (&error);
        }

      if (value != NULL)
        {
          gchar *trimmed = g_strstrip (g_strdup (value));
          secret_password_free (value);

          if (*trimmed != '\0')
            return trimmed;

          g_free (trimmed);
        }
    }
#endif

  return NULL;
}

static gboolean
api_key_store_secret (const gchar *value)
{
#ifdef HAVE_LIBSECRET
  if (value == NULL)
    return FALSE;

  GError *error = NULL;
  gboolean stored = secret_password_store_sync (&cn_api_key_schema,
                                                SECRET_COLLECTION_DEFAULT,
                                                "NCPD Nexus API key", value,
                                                NULL, &error,
                                                "account", "api_key", NULL);

  if (!stored && error != NULL)
    {
      g_warning ("Cannot store the Nexus API key in the system keyring: %s",
                 error->message);
      g_clear_error (&error);
    }

  return stored;
#else
  (void) value;
  return FALSE;
#endif
}

static void
api_key_clear_secret (void)
{
#ifdef HAVE_LIBSECRET
  GError *error = NULL;
  secret_password_clear_sync (&cn_api_key_schema, NULL, &error,
                              "account", "api_key", NULL);

  if (error != NULL)
    g_clear_error (&error);

  error = NULL;
  secret_password_clear_sync (&cn_api_key_legacy_schema, NULL, &error,
                              "account", "api_key", NULL);

  if (error != NULL)
    g_clear_error (&error);
#endif
}

gchar *
cn_settings_default_path (void)
{
  const gchar *override = cn_env_override ("SETTINGS_FILE");

  if (override != NULL && *override != '\0')
    return g_strdup (override);

  return g_build_filename (g_get_user_config_dir (), "ncpd",
                           "settings.ini", NULL);
}

static gchar *
take_value (GHashTable *values, const gchar *key)
{
  const gchar *value = g_hash_table_lookup (values, key);
  gchar *copy = g_strdup (value != NULL ? value : "");
  g_strstrip (copy);
  return copy;
}

static gboolean
parse_bool (const gchar *value, gboolean fallback)
{
  if (value == NULL || *value == '\0')
    return fallback;

  if (g_ascii_strcasecmp (value, "true") == 0 ||
      g_ascii_strcasecmp (value, "yes") == 0 ||
      g_ascii_strcasecmp (value, "on") == 0 ||
      g_strcmp0 (value, "1") == 0)
    return TRUE;

  if (g_ascii_strcasecmp (value, "false") == 0 ||
      g_ascii_strcasecmp (value, "no") == 0 ||
      g_ascii_strcasecmp (value, "off") == 0 ||
      g_strcmp0 (value, "0") == 0)
    return FALSE;

  return fallback;
}

static guint
parse_page_size (const gchar *value)
{
  if (value == NULL || *value == '\0')
    return CN_SETTINGS_DEFAULT_STORE_PAGE_SIZE;

  gchar *end = NULL;
  gint64 parsed = g_ascii_strtoll (value, &end, 10);

  if (end == value || (end != NULL && *end != '\0'))
    return CN_SETTINGS_DEFAULT_STORE_PAGE_SIZE;

  if (parsed < CN_SETTINGS_MIN_STORE_PAGE_SIZE)
    parsed = CN_SETTINGS_MIN_STORE_PAGE_SIZE;

  if (parsed > CN_SETTINGS_MAX_STORE_PAGE_SIZE)
    parsed = CN_SETTINGS_MAX_STORE_PAGE_SIZE;

  return (guint) parsed;
}

static void
set_defaults (CnSettings *settings)
{
  settings->client_id = g_strdup ("");
  settings->api_key = g_strdup ("");
  settings->github_repo = g_strdup (CN_GITHUB_REPO);
  settings->pack_source_url = g_strdup_printf (
    "https://github.com/%s/releases/latest/download/pack.json",
    CN_GITHUB_REPO);

  settings->mods_dir = g_strdup ("");
  settings->downloads_dir = g_strdup ("");
  settings->amethyst_dir = g_strdup ("");
  settings->store_page_size = CN_SETTINGS_DEFAULT_STORE_PAGE_SIZE;
  settings->hide_adult = TRUE;
  settings->auto_update_check = TRUE;
  settings->deploy_mode = CN_DEPLOY_HARDLINK;
  settings->launch_args = g_strdup ("");
  settings->proton_env = g_strdup ("");
  settings->dll_overrides = g_strdup ("");
  settings->launch_redmod = FALSE;
}

static gchar *
legacy_plaintext_api_key (void)
{
  gchar *legacy = cn_legacy_config_path ("settings.ini");
  GHashTable *values = cn_parse_ini_file (legacy);
  gchar *key = NULL;

  if (values != NULL)
    {
      const gchar *value = g_hash_table_lookup (values, "api_key");

      if (value != NULL && *value != '\0')
        key = g_strstrip (g_strdup (value));

      g_hash_table_destroy (values);
    }

  g_free (legacy);
  return key;
}

CnSettings *
cn_settings_load (void)
{
  CnSettings *settings = g_new0 (CnSettings, 1);
  gchar *path = cn_settings_default_path ();
  GHashTable *values = cn_parse_ini_file (path);
  const gchar *override = cn_env_override ("SETTINGS_FILE");

  /* First launch after the NCPD rename: read the old settings file so the
   * stored account/API key and preferences carry over. Saves always go to the
   * new path. */
  if (values == NULL && (override == NULL || *override == '\0'))
    {
      gchar *legacy = cn_legacy_config_path ("settings.ini");

      if (g_file_test (legacy, G_FILE_TEST_IS_REGULAR))
        {
          values = cn_parse_ini_file (legacy);

          if (values != NULL)
            g_info ("Imported legacy settings from %s", legacy);
        }

      g_free (legacy);
    }

  g_free (path);

  if (values == NULL)
    {
      set_defaults (settings);

      /* A missing settings file must not hide a key stored in the system
       * keyring. Fall back to the pre-rename plaintext file only when no
       * explicit settings-file override is in use. */
      g_free (settings->api_key);
      settings->api_key = api_key_lookup_secret ();

      if (settings->api_key == NULL &&
          (override == NULL || *override == '\0'))
        settings->api_key = legacy_plaintext_api_key ();

      if (settings->api_key == NULL)
        settings->api_key = g_strdup ("");

      return settings;
    }

  settings->client_id = take_value (values, "client_id");
  /* Prefer a non-empty legacy plaintext value from an existing settings file
   * so first launch after upgrade migrates it into libsecret on save. */
  settings->api_key = take_value (values, "api_key");

  if (settings->api_key == NULL || *settings->api_key == '\0')
    {
      g_free (settings->api_key);
      settings->api_key = api_key_lookup_secret ();

      /* The current settings file can exist with a blank api_key while a
       * pre-rename plaintext key is still on disk (for example after the
       * secret entry was lost). Consult it after the keyring. */
      if (settings->api_key == NULL &&
          (override == NULL || *override == '\0'))
        settings->api_key = legacy_plaintext_api_key ();

      if (settings->api_key == NULL)
        settings->api_key = g_strdup ("");
    }

  settings->pack_source_url = take_value (values, "pack_source_url");
  settings->github_repo = take_value (values, "github_repo");

  settings->mods_dir = take_value (values, "mods_dir");
  settings->downloads_dir = take_value (values, "downloads_dir");
  settings->amethyst_dir = take_value (values, "amethyst_dir");

  settings->store_page_size = parse_page_size (
    g_hash_table_lookup (values, "store_page_size"));
  settings->hide_adult = parse_bool (
    g_hash_table_lookup (values, "hide_adult"), TRUE);
  settings->auto_update_check = parse_bool (
    g_hash_table_lookup (values, "auto_update_check"), TRUE);
  settings->deploy_mode = cn_deploy_mode_from_string (
    g_hash_table_lookup (values, "deploy_mode"));
  settings->launch_args = take_value (values, "launch_args");
  settings->proton_env = take_value (values, "proton_env");
  settings->dll_overrides = take_value (values, "dll_overrides");
  settings->launch_redmod = parse_bool (
    g_hash_table_lookup (values, "launch_redmod"), FALSE);

  if (settings->github_repo == NULL || *settings->github_repo == '\0')
    {
      g_free (settings->github_repo);
      settings->github_repo = g_strdup (CN_GITHUB_REPO);
    }
  else if (g_strcmp0 (settings->github_repo, CN_LEGACY_GITHUB_REPO) == 0)
    {
      /* Follow the repository rename unless the user chose a custom repo. */
      g_free (settings->github_repo);
      settings->github_repo = g_strdup (CN_GITHUB_REPO);
    }

  if (settings->pack_source_url != NULL &&
      strstr (settings->pack_source_url,
              CN_LEGACY_GITHUB_HOST_PATH) != NULL)
    {
      g_free (settings->pack_source_url);
      settings->pack_source_url = g_strdup_printf (
        "https://github.com/%s/releases/latest/download/pack.json",
        settings->github_repo);
    }

  if (settings->pack_source_url == NULL || *settings->pack_source_url == '\0')
    {
      g_free (settings->pack_source_url);
      settings->pack_source_url = g_strdup_printf (
        "https://github.com/%s/releases/latest/download/pack.json",
        settings->github_repo);
    }

  g_hash_table_destroy (values);
  return settings;
}

gboolean
cn_settings_save (CnSettings *settings, GError **error)
{
  if (settings == NULL)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Settings are not set");
      return FALSE;
    }

  gchar *path = cn_settings_default_path ();
  gchar *directory = g_path_get_dirname (path);

  if (g_mkdir_with_parents (directory, 0755) != 0)
    {
      g_set_error (error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Cannot create '%s'", directory);
      g_free (directory);
      g_free (path);
      return FALSE;
    }

  guint page_size = settings->store_page_size;
  if (page_size < CN_SETTINGS_MIN_STORE_PAGE_SIZE ||
      page_size > CN_SETTINGS_MAX_STORE_PAGE_SIZE)
    page_size = CN_SETTINGS_DEFAULT_STORE_PAGE_SIZE;

  const gchar *api_key = settings->api_key != NULL ? settings->api_key : "";
  gboolean key_in_secret = FALSE;

  if (*api_key == '\0')
    api_key_clear_secret ();
  else
    key_in_secret = api_key_store_secret (api_key);

  gchar *contents = g_strdup_printf (
    "[account]\n"
    "client_id=%s\n"
    "api_key=%s\n"
    "\n[pack]\n"
    "pack_source_url=%s\n"
    "\n[updates]\n"
    "github_repo=%s\n"
    "\n[paths]\n"
    "mods_dir=%s\n"
    "downloads_dir=%s\n"
    "amethyst_dir=%s\n"
    "\n[store]\n"
    "store_page_size=%u\n"
    "hide_adult=%s\n"
    "\n[behavior]\n"
    "auto_update_check=%s\n"
    "deploy_mode=%s\n"
    "\n[launch]\n"
    "launch_args=%s\n"
    "proton_env=%s\n"
    "dll_overrides=%s\n"
    "launch_redmod=%s\n",
    settings->client_id != NULL ? settings->client_id : "",
    key_in_secret ? "" : api_key,
    settings->pack_source_url != NULL ? settings->pack_source_url : "",
    settings->github_repo != NULL ? settings->github_repo : "",
    settings->mods_dir != NULL ? settings->mods_dir : "",
    settings->downloads_dir != NULL ? settings->downloads_dir : "",
    settings->amethyst_dir != NULL ? settings->amethyst_dir : "",
    page_size,
    settings->hide_adult ? "true" : "false",
    settings->auto_update_check ? "true" : "false",
    cn_deploy_mode_to_string (settings->deploy_mode),
    settings->launch_args != NULL ? settings->launch_args : "",
    settings->proton_env != NULL ? settings->proton_env : "",
    settings->dll_overrides != NULL ? settings->dll_overrides : "",
    settings->launch_redmod ? "true" : "false");

  gboolean ok = g_file_set_contents (path, contents, -1, error);

  if (ok)
    g_chmod (path, 0600);

  g_free (contents);
  g_free (directory);
  g_free (path);

  return ok;
}

void
cn_settings_free (CnSettings *settings)
{
  if (settings == NULL)
    return;

  g_free (settings->client_id);
  g_free (settings->api_key);
  g_free (settings->pack_source_url);
  g_free (settings->github_repo);
  g_free (settings->mods_dir);
  g_free (settings->downloads_dir);
  g_free (settings->amethyst_dir);
  g_free (settings->launch_args);
  g_free (settings->proton_env);
  g_free (settings->dll_overrides);
  g_free (settings);
}
