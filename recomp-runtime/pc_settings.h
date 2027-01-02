/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_PC_SETTINGS_H
#define DOA3_RECOMP_PC_SETTINGS_H

#include <cstddef>
#include <string>
#include <vector>

/* The in-game PC Settings page's rows and their values in the launchers'
   private/launcher.json. pc_settings_menu.cpp draws the page.

   To add a setting, add a line to the table in pc_settings.cpp. */

enum class RecompPcPage { Display, Graphics, Audio, Gameplay, Hud, Controllers, Count };

/* How a change takes effect in the running game; NextStart when it cannot. */
enum class RecompPcApply {
    NextStart, Volume, DisplayMode, Fps, KeyboardPort, Socd, StickDeadzone,
    FreeCamera, CpuCostumes, StageSelect, SelectMemory, ComboHud, FrameData
};

/* value is launcher.json's scalar without quotes, env the text the setting's
   variable takes. The last choice's value may be null: it then stands for
   every value the other choices do not name (an ultrawide "W:H"). */
struct RecompPcChoice {
    const char *name, *value, *env;
};

struct RecompPcSetting {
    RecompPcPage page;
    const char *label, *info, *key, *env;
    const RecompPcChoice *choices;
    int count;
    int fallback;  // the choice a missing key starts the game with
    bool text;     // the file holds a string
    bool launcher; // every launcher sets env from the key; the runner reads the others itself
    bool offline;  // changes the game rather than this PC, so an online session hides it
    RecompPcApply apply;
};

extern const RecompPcSetting recomp_pc_settings[];
extern const std::size_t recomp_pc_setting_count;

/* A setting's choice, or -1 for a value in the file that is none of them,
   whose text is then in other. */
struct RecompPcValue {
    int choice = 0;
    std::string other;
};
using RecompPcValues = std::vector<RecompPcValue>;

/* Reads every setting. False when the file is there but cannot be read as
   JSON; the values are then the fallbacks, and a save would refuse. */
bool recomp_pc_settings_load(const std::string &path, RecompPcValues *values);
/* Writes the settings whose choice differs between saved and values into the
   file as it is now, keeping every other key. False, leaving the file alone,
   when it cannot be read as JSON or replaced. ultrawide is the shape the
   Screen row's Ultrawide saves. */
bool recomp_pc_settings_save(const std::string &path, const RecompPcValues &saved, const RecompPcValues &values,
    const std::string &ultrawide);
/* At start: sets the variable of each setting the launchers do not pass on,
   from its key, unless the variable is already set. */
void recomp_pc_settings_export(const std::string &path);
/* The choice the game started with: that of its variable, which wins over the
   file, else the saved one. */
int recomp_pc_setting_started(const RecompPcSetting &setting, const RecompPcValue &saved);
void recomp_pc_settings_set_env(const char *name, const char *value);

#endif
