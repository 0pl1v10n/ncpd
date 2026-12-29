#pragma once

#include "cn-archive.h"
#include "cn-fomod.h"

#include <glib.h>

/* Interactive installer model for archive installs.
 *
 * NCPD understands three structured archive layouts in addition to plain
 * archives:
 *
 *   FOMOD  - fomod/ModuleConfig.xml with install steps, groups and plugins.
 *   BAIN   - numbered sub-package folders ("00 Core", "01 Optional", ...).
 *   Bundle - two or more independent mod roots below one wrapper folder.
 *
 * cn_wizard_new() extracts the archive into a private temporary directory and
 * fills the wizard model with default selections. The UI or CLI can toggle
 * options with cn_wizard_set_option(), then call cn_wizard_install() to build
 * complete mod folders in a staging directory and atomically swap them into
 * the mod library. cn_wizard_free() removes any remaining temporary files. */

typedef enum
{
  CN_WIZARD_PLAIN = 0,
  CN_WIZARD_FOMOD,
  CN_WIZARD_BAIN,
  CN_WIZARD_BUNDLE
} CnWizardKind;

typedef struct
{
  gchar *id;
  gchar *label;
  gchar *description;
  gboolean selected;
  gboolean disabled; /* NotUsable or otherwise unavailable */
} CnWizardOption;

typedef struct
{
  gchar *name;
  gchar *description;
  gboolean multi; /* TRUE: checkbox group, FALSE: radio/exclusive */
  GPtrArray *options; /* CnWizardOption * */
} CnWizardGroup;

typedef struct
{
  CnWizardKind kind;
  gchar *archive;
  gchar *extract_root;
  gchar *content_root;
  gchar *fomod_base;
  gchar *fomod_config_path;
  CnFomodConfig *fomod;
  GPtrArray *groups; /* CnWizardGroup * */
} CnWizard;

const gchar *cn_wizard_kind_name (CnWizardKind kind);

/* Inspect @archive. Extracts into a private temporary directory; the caller
 * owns the result and frees it with cn_wizard_free(). */
CnWizard *cn_wizard_new (const gchar *archive, GError **error);
void cn_wizard_free (CnWizard *wizard);

/* Select or clear one option. For exclusive groups selecting an option clears
 * its siblings. Returns FALSE when the group/option does not exist or is
 * disabled. */
gboolean cn_wizard_set_option (CnWizard *wizard,
                               guint group,
                               const gchar *option_id,
                               gboolean selected);

/* Reset every option to the parser's/default installer's selection. */
void cn_wizard_reset_defaults (CnWizard *wizard);

/* Build a plain, FOMOD, BAIN or bundle install into @mods_root. Existing mod
 * folders are replaced transactionally when @replace_existing is TRUE. On
 * success @installed_paths (optional) receives one owned path per installed
 * folder (even FOMOD/BAIN/plain install exactly one path). */
gboolean cn_wizard_install (CnWizard *wizard,
                            const gchar *mods_root,
                            const CnArchiveIdentity *identity,
                            gboolean replace_existing,
                            GPtrArray **installed_paths,
                            GError **error);
