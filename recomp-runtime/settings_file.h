/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_SETTINGS_FILE_H
#define DOA3_RECOMP_SETTINGS_FILE_H

#include <string>
#include <utility>
#include <vector>

/* private/launcher.json, which the launchers and the runtime share, read and
   written whole. Ported from the DOA2U port. */

/* One flat JSON object: each key with its value's source text, in order.
   Nested values are kept whole; the file only ever holds scalars. */
using RecompSettingsEntries = std::vector<std::pair<std::string, std::string>>;

bool recomp_settings_read(const std::string &path, std::string *out);
bool recomp_settings_parse(const std::string &text, RecompSettingsEntries *entries);
/* A JSON string value's text, for the plain strings the file holds; false for
   any other value or an escaped string. */
bool recomp_settings_string(const std::string &value, std::string *out);
const std::string *recomp_settings_find(const RecompSettingsEntries &entries, const std::string &key);
/* Sets a key's source text in place, or adds the key at the end. */
void recomp_settings_put(RecompSettingsEntries *entries, const std::string &key, std::string value);
/* Written beside the file and renamed over it, so a failed save keeps the
   old file. */
bool recomp_settings_write(const std::string &path, const RecompSettingsEntries &entries);

#endif
