/* App manifest: every app module in apps/ registers its scene here.
 * The shell never includes this layer; main.c owns the call. */
#include "apps/apps.h"

#include "apps/app_auth.h"
#include "apps/app_calc.h"
#include "apps/app_calendar.h"
#include "apps/app_clock.h"
#include "apps/app_files.h"
#include "apps/app_games.h"
#include "apps/app_meditation.h"
#include "apps/app_music.h"
#include "apps/app_notes.h"
#include "apps/app_phonebook.h"
#include "apps/app_photos.h"
#include "apps/app_reader.h"
#include "apps/app_sysmon.h"
#include "services/scene.h"

void apps_register_all(void)
{
    (void)scene_register(app_calc_scene());
    (void)scene_register(app_clock_alarm_scene());
    (void)scene_register(app_clock_stopwatch_scene());
    (void)scene_register(app_clock_countdown_scene());
    (void)scene_register(app_clock_pomodoro_scene());
    app_clock_register_home_timer();
    (void)scene_register(app_calendar_scene());
    (void)scene_register(app_games_snake_scene());
    (void)scene_register(app_games_simon_scene());
    (void)scene_register(app_auth_scene());
    (void)scene_register(app_auth_detail_scene());
    (void)scene_register(app_auth_import_scene());
    (void)scene_register(app_sysmon_scene());
    (void)scene_register(app_files_scene());
    (void)scene_register(app_hex_scene());
    (void)scene_register(app_text_scene());
    (void)scene_register(app_reader_scene());
    (void)scene_register(app_photos_scene());
    (void)scene_register(app_music_scene());
    (void)scene_register(app_phonebook_scene());
    (void)scene_register(app_notes_scene());
    (void)scene_register(app_meditation_scene());
    (void)scene_register(app_calendar_events_scene());
}
