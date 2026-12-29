#include "cn-legacy.h"

gchar *
cn_legacy_env_name (const gchar *suffix)
{
  if (suffix == NULL)
    return g_strdup (CN_LEGACY_ENV_PREFIX);

  return g_strconcat (CN_LEGACY_ENV_PREFIX, suffix, NULL);
}

gchar *
cn_legacy_config_path (const gchar *name)
{
  return g_build_filename (g_get_user_config_dir (), CN_LEGACY_CONFIG_DIR,
                            name, NULL);
}

gchar *
cn_legacy_data_path (const gchar *name)
{
  return g_build_filename (g_get_user_data_dir (), CN_LEGACY_DATA_DIR,
                            name, NULL);
}

gchar *
cn_legacy_mods_path (const gchar *parent)
{
  if (parent == NULL)
    return NULL;

  return g_build_filename (parent, CN_LEGACY_MODS_DIR, NULL);
}
