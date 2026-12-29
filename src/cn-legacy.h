#pragma once

#include <glib.h>

/*
 * Frozen pre-rename identifiers.
 *
 * This header is the single source location for names that have to remain
 * byte-identical when reading data written by the old application name:
 * environment variables, XDG directories, and libsecret schemas.  Do not use
 * these identifiers for new files, settings, secrets, or documentation.
 *
 * When legacy migration support is dropped, remove this module and the
 * migration fallbacks that use it.
 */
#define CN_LEGACY_ENV_PREFIX            "CYBER_NEXUS_"
#define CN_LEGACY_CONFIG_DIR            "cyber-nexus"
#define CN_LEGACY_DATA_DIR              "cyber-nexus"
#define CN_LEGACY_MODS_DIR              "cyber-nexus-mods"
#define CN_LEGACY_GITHUB_REPO           "0pl1v10n/cyber-nexus"
#define CN_LEGACY_GITHUB_HOST_PATH      "github.com/0pl1v10n/cyber-nexus"
#define CN_LEGACY_API_KEY_SECRET_SCHEMA "io.github._0pl1v10n.CyberNexus.ApiKey"
#define CN_LEGACY_TOKEN_SECRET_SCHEMA   "io.github._0pl1v10n.CyberNexus.Token"

gchar *cn_legacy_env_name (const gchar *suffix);
gchar *cn_legacy_config_path (const gchar *name);
gchar *cn_legacy_data_path (const gchar *name);
gchar *cn_legacy_mods_path (const gchar *parent);
