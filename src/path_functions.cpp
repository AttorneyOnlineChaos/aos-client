#include "asset_lookup.h"

#include "core/logging.h"
#include "file_functions.h"
#include "options.h"
#include "spritechat_defs.h"

#include <QDir>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringBuilder>

#ifdef BASE_OVERRIDE
#include "base_override.h"
#endif

// this is a quite broad generalization
// the most common OSes(mac and windows) are _usually_ case insensitive
// however, there do exist mac installations with case sensitive filesystems
// in that case, define CASE_SENSITIVE_FILESYSTEM and compile on a mac
#if (defined(LINUX) || defined(__linux__))
#define CASE_SENSITIVE_FILESYSTEM
#endif

static bool is_power_2(unsigned int n)
{
  unsigned int r = 0;
  while (n)
  {
    r += n & 1;
    n >>= 1;
  }

  return r == 1;
}

spritechat::AssetLookup::AssetLookup()
{
  asset_lookup_cache.reserve(2048);
}

spritechat::VPath spritechat::AssetLookup::get_theme_path(const QString &p_file, QString p_theme)
{
  if (p_theme == "")
  {
    p_theme = Options::getInstance().theme();
  }

  return VPath("themes/" + p_theme + "/" + p_file);
}

spritechat::VPath spritechat::AssetLookup::get_character_path(const QString &p_char, const QString &p_file)
{
  return VPath("characters/" + p_char + "/" + p_file);
}

spritechat::VPath spritechat::AssetLookup::get_misc_path(const QString &p_misc, const QString &p_file)
{
  return VPath("misc/" + p_misc + "/" + p_file);
}

spritechat::VPath spritechat::AssetLookup::get_sounds_path(const QString &p_file)
{
  return VPath("sounds/general/" + p_file);
}

spritechat::VPath spritechat::AssetLookup::get_music_path(const QString &p_song)
{
  if (p_song.startsWith("http"))
  {
    return VPath(p_song); // url
  }

  return VPath("sounds/music/" + p_song);
}

spritechat::VPath spritechat::AssetLookup::get_background_path(const QString &p_file)
{
  if (!_currentBackground.isEmpty())
  {
    return VPath("Backgrounds/" + _currentBackground + "/" + p_file);
  }

  return get_default_background_path(p_file);
}

void spritechat::AssetLookup::setCurrentBackground(const QString &background)
{
  _currentBackground = background;
}

spritechat::VPath spritechat::AssetLookup::get_default_background_path(const QString &p_file)
{
  return VPath("Backgrounds/default/" + p_file);
}

QStringList spritechat::AssetLookup::get_background_positions()
{
  static const QList<QPair<QString, QString>> positions = {
      {"def", "defenseempty"}, {"hld", "helperstand"}, {"pro", "prosecutorempty"},
      {"hlp", "prohelperstand"}, {"wit", "witnessempty"}, {"jud", "judgestand"},
      {"jur", "jurystand"}, {"sea", "seancestand"}};
  QStringList result;
  for (const auto &position : positions)
  {
    if (file_exists(get_image_suffix(get_background_path(position.first)))
        || file_exists(get_image_suffix(get_background_path(position.second))))
    {
      result.append(position.first);
    }
  }
  if (file_exists(get_image_suffix(get_background_path("court"))))
  {
    for (const QString &position : {QStringLiteral("def"), QStringLiteral("wit"), QStringLiteral("pro")})
    {
      if (!read_design_ini("court:" + position + "/origin", get_background_path("design.ini")).isEmpty())
      {
        result.append(position);
      }
    }
  }
  for (const QString &position : read_design_ini("positions", get_background_path("design.ini")).split(","))
  {
    if (file_exists(get_image_suffix(get_background_path(position.split(":")[0]))))
    {
      result.append(position);
    }
  }
  return result;
}

spritechat::BackgroundPosition spritechat::AssetLookup::get_pos_path(const QString &pos)
{
  // witness is default if pos is invalid
  QString f_pos = pos;

  // legacy overrides for new format if found
  if (file_exists(get_image_suffix(get_background_path("court"))))
  {
    if (!read_design_ini("court:" + f_pos + "/origin", get_background_path("design.ini")).isEmpty())
    {
      f_pos = QString("court:%1").arg(f_pos);
    }
  }

  QStringList f_pos_split = f_pos.split(":");

  std::optional<int> origin;
  {
    bool ok;
    int result = read_design_ini(f_pos + "/origin", get_background_path("design.ini")).toInt(&ok);
    if (ok)
    {
      origin = result;
    }
  }

  QString f_background;
  QString f_desk_image;
  if (file_exists(get_image_suffix(get_background_path("witnessempty"))))
  {
    f_background = "witnessempty";
    f_desk_image = "stand";
  }
  else
  {
    f_background = "wit";
    f_desk_image = "wit_overlay";
  }

  if (pos == "def" && file_exists(get_image_suffix(get_background_path("defenseempty"))))
  {
    f_background = "defenseempty";
    f_desk_image = "defensedesk";
  }
  else if (pos == "pro" && file_exists(get_image_suffix(get_background_path("prosecutorempty"))))
  {
    f_background = "prosecutorempty";
    f_desk_image = "prosecutiondesk";
  }
  else if (pos == "jud" && file_exists(get_image_suffix(get_background_path("judgestand"))))
  {
    f_background = "judgestand";
    f_desk_image = "judgedesk";
  }
  else if (pos == "hld" && file_exists(get_image_suffix(get_background_path("helperstand"))))
  {
    f_background = "helperstand";
    f_desk_image = "helperdesk";
  }
  else if (pos == "hlp" && file_exists(get_image_suffix(get_background_path("prohelperstand"))))
  {
    f_background = "prohelperstand";
    f_desk_image = "prohelperdesk";
  }
  else if (pos == "jur" && file_exists(get_image_suffix(get_background_path("jurystand"))))
  {
    f_background = "jurystand";
    f_desk_image = "jurydesk";
  }
  else if (pos == "sea" && file_exists(get_image_suffix(get_background_path("seancestand"))))
  {
    f_background = "seancestand";
    f_desk_image = "seancedesk";
  }

  if (file_exists(get_image_suffix(get_background_path(f_pos_split[0])))) // Unique pos path
  {
    f_background = f_pos_split[0];
    f_desk_image = f_pos_split[0] + "_overlay";
  }

  QString desk_override = read_design_ini("overlays/" + f_background, get_background_path("design.ini"));
  if (desk_override != "")
  {
    f_desk_image = desk_override;
  }

  return {f_background, f_desk_image, origin};
}

spritechat::VPath spritechat::AssetLookup::get_evidence_path(const QString &p_file)
{
  return VPath("evidence/" + p_file);
}

QList<spritechat::VPath> spritechat::AssetLookup::get_asset_paths(const QString &p_element, const QString &p_theme, const QString &p_subtheme, const QString &p_default_theme, const QString &p_misc, const QString &p_character, const QString &p_placeholder)
{
  QList<VPath> pathlist;
  if (p_character != "")
  {
    pathlist += get_character_path(p_character, p_element); // Character folder
  }

  if (p_misc != "" && p_theme != "" && p_subtheme != "")
  {
    pathlist += get_theme_path("misc/" + p_misc + "/" + p_element, p_theme + "/" + p_subtheme); // Subtheme misc path
  }

  if (p_misc != "" && p_theme != "")
  {
    pathlist += get_theme_path("misc/" + p_misc + "/" + p_element, p_theme); // Theme misc path
  }

  if (p_theme != "" && p_subtheme != "")
  {
    pathlist += get_theme_path(p_element, p_theme + "/" + p_subtheme); // Subtheme path
  }

  if (p_misc != "")
  {
    pathlist += get_misc_path(p_misc, p_element); // Base misc path
  }

  if (p_theme != "")
  {
    pathlist += get_theme_path(p_element, p_theme); // Theme path
  }

  if (p_default_theme != "")
  {
    pathlist += get_theme_path(p_element, p_default_theme); // Default theme path
  }

  pathlist += VPath(p_element); // The path by itself
  if (p_placeholder != "" && p_theme != "")
  {
    pathlist += get_theme_path(p_placeholder, p_theme); // Placeholder path
  }

  if (p_placeholder != "" && p_default_theme != "")
  {
    pathlist += get_theme_path(p_placeholder, p_default_theme); // Default placeholder path
  }

  return pathlist;
}

QString spritechat::AssetLookup::get_asset_path(const QList<VPath> &pathlist)
{
  for (const VPath &p : pathlist)
  {
    QString path = get_real_path(p);
    if (!path.isEmpty())
    {
      return path;
    }
  }

  return QString();
}

QString spritechat::AssetLookup::get_image_path(const QList<VPath> &pathlist, int &index, bool static_image)
{
  for (int i = 0; i < pathlist.size(); i++)
  {
    QString path = get_image_suffix(pathlist[i], static_image);
    if (!path.isEmpty())
    {
      index = i;
      return path;
    }
  }

  return QString();
}

QString spritechat::AssetLookup::get_image_path(const QList<VPath> &pathlist, bool static_image)
{
  int dummy;
  return get_image_path(pathlist, dummy, static_image);
}

QString spritechat::AssetLookup::get_sfx_path(const QList<VPath> &pathlist)
{
  for (const VPath &p : pathlist)
  {
    QString path = get_sfx_suffix(p);
    if (!path.isEmpty())
    {
      return path;
    }
  }

  return QString();
}

QString spritechat::AssetLookup::get_config_value(const QString &p_identifier, const QString &p_config, const QString &p_theme, const QString &p_subtheme, const QString &p_default_theme, const QString &p_misc)
{
  QString path;
  const auto paths = get_asset_paths(p_config, p_theme, p_subtheme, p_default_theme, p_misc);
  for (const VPath &p : paths)
  {
    path = get_real_path(p);
    if (!path.isEmpty())
    {
      QSettings settings(path, QSettings::IniFormat);
      QVariant value = settings.value(p_identifier);
      if (value.typeId() == QMetaType::QStringList)
      {
        return value.toStringList().join(",");
      }
      else if (!value.isNull())
      {
        return value.toString();
      }
    }
  }

  return "";
}

QString spritechat::AssetLookup::get_asset(const QString &p_element, const QString &p_theme, const QString &p_subtheme, const QString &p_default_theme, const QString &p_misc, const QString &p_character, const QString &p_placeholder)
{
  QString ret = get_asset_path(get_asset_paths(p_element, p_theme, p_subtheme, p_default_theme, p_misc, p_character, p_placeholder));
  if (ret.isEmpty())
  {
    zWarning(log::asset) << "could not find asset" << p_element << "- theme:" << p_theme << "misc:" << p_misc << "char:" << p_character;
  }

  return ret;
}

QString spritechat::AssetLookup::get_image(const QString &p_element, const QString &p_theme, const QString &p_subtheme, const QString &p_default_theme, const QString &p_misc, const QString &p_character, const QString &p_placeholder, bool static_image)
{
  QString ret = get_image_path(get_asset_paths(p_element, p_theme, p_subtheme, p_default_theme, p_misc, p_character, p_placeholder), static_image);
  if (ret.isEmpty())
  {
    zWarning(log::asset) << "could not find image" << p_element << "- theme:" << p_theme << "misc:" << p_misc << "char:" << p_character << "static:" << static_image;
  }

  return ret;
}

QString spritechat::AssetLookup::get_sfx(const QString &p_sfx, const QString &p_misc, const QString &p_character)
{
  QList<VPath> pathlist;
  // Sounds subfolder is prioritized for organization sake
  pathlist += get_asset_paths("sounds/" + p_sfx, Options::getInstance().theme(), Options::getInstance().subTheme(), DEFAULT_THEME, p_misc, p_character);
  // If sound subfolder not found, search just for SFX
  pathlist += get_asset_paths(p_sfx, Options::getInstance().theme(), Options::getInstance().subTheme(), DEFAULT_THEME, p_misc, p_character);
  // If SFX not found, search base/sounds/general/ folder
  pathlist += get_sounds_path(p_sfx);
  QString ret = get_sfx_path(pathlist);
  if (ret.isEmpty())
  {
    zWarning(log::asset) << "could not find sfx" << p_sfx << "- char:" << p_character << "misc:" << p_misc;
  }

  return ret;
}

QString spritechat::AssetLookup::get_case_sensitive_path(const QString &p_file)
{
#ifndef CASE_SENSITIVE_FILESYSTEM
  return p_file;
#endif

  // first, check to see if it's actually there (also serves as base case for
  // recursion)
  QFileInfo file(p_file);
  QString file_basename = file.fileName();
  if (exists(p_file))
  {
    return p_file;
  }

  QString file_parent_dir = get_case_sensitive_path(file.absolutePath());

  // second, does it exist in the new parent dir?
  if (exists(file_parent_dir + "/" + file_basename))
  {
    return file_parent_dir + "/" + file_basename;
  }

  // last resort, dirlist parent dir and find case insensitive match
  if (!dir_listing_exist_cache.contains(qHash(file_parent_dir)))
  {
    QStringList files = QDir(file_parent_dir).entryList();
    for (const QString &file : files)
    {
      dir_listing_cache.insert(qHash(file_parent_dir % QChar('/') % file.toLower()), file);
    }

    dir_listing_exist_cache.insert(qHash(file_parent_dir));
  }

  QString found_file = dir_listing_cache.value(qHash(file_parent_dir % QChar('/') % file_basename.toLower()));

  if (!found_file.isEmpty())
  {
    return file_parent_dir + "/" + found_file;
  }

  // if nothing is found, let the caller handle the missing file
  return file_parent_dir + "/" + file_basename;
}

QString spritechat::AssetLookup::get_real_path(const VPath &vpath, const QStringList &suffixes)
{
  // Try cache first
  QString phys_path = asset_lookup_cache.value(qHash(vpath));
  if (!phys_path.isEmpty() && exists(phys_path))
  {
    for (const QString &suffix : suffixes)
    { // make sure cached asset is the right type
      if (phys_path.endsWith(suffix, Qt::CaseInsensitive))
      {
        return phys_path;
      }
    }
  }

  // Cache miss; try all known mount paths
  QStringList bases = Options::getInstance().mountPaths();
  bases.prepend(get_base_path());
  // base
  // content 1
  // content 2

  // We search last to first
  std::reverse(bases.begin(), bases.end());

  // content 2
  // content 1
  // base
  for (const QString &base : bases)
  {
    for (const QString &suffix : suffixes)
    {
      QDir baseDir(base);
      QString path = baseDir.absoluteFilePath(vpath.toQString() + suffix);
      if (!path.startsWith(baseDir.absolutePath()))
      {
        zWarning(log::asset) << "invalid path" << path << "(path is outside vfs)";
        break;
      }

      path = get_case_sensitive_path(path);
      if (exists(path))
      {
        asset_lookup_cache.insert(qHash(vpath), path);
        unsigned int cache_size = asset_lookup_cache.size();
        if (is_power_2(cache_size))
        {
          zDebug(log::asset) << "lookup cache has reached" << cache_size << "entries";
        }

        return path;
      }
    }
  }

  // Not found in mount paths; check if the file is remote
  QString remotePath = vpath.toQString();
  if (remotePath.startsWith("http:") || remotePath.startsWith("https:"))
  {
    return remotePath;
  }

  // File or directory not found
  return QString();
}

QStringList spritechat::AssetLookup::get_real_paths(const VPath &vpath)
{
  QStringList mounts = Options::getInstance().mountPaths();
  mounts.prepend(get_base_path());

  QStringList result;
  for (const QString &mount : mounts)
  {
    QDir dir(mount);
    QString path = get_case_sensitive_path(dir.absoluteFilePath(vpath.toQString()));
    if (exists(path))
    {
      result.append(path);
    }
  }

  return result;
}
