#include "ReleaseNotes.h"

#include <BoardConfig.h>

#include "CrossPointState.h"

namespace ReleaseNotes {

const Item ITEMS[] = {
    {StrId::STR_GUIDE_INTRO_TITLE, StrId::STR_GUIDE_INTRO_BODY},
    {StrId::STR_GUIDE_BF_LINK_TITLE, StrId::STR_GUIDE_BF_LINK_BODY},
    {StrId::STR_GUIDE_BF_SYNC_TITLE, StrId::STR_GUIDE_BF_SYNC_BODY},
    {StrId::STR_GUIDE_HC_KEY_TITLE, StrId::STR_GUIDE_HC_KEY_BODY},
    {StrId::STR_GUIDE_HC_SYNC_TITLE, StrId::STR_GUIDE_HC_SYNC_BODY},
#if FREEINK_CAP_TOUCH
    // No front buttons to remap (SettingsActivity hides Remap Front Buttons);
    // Reader Controls binds the tap zones and home pad instead.
    {StrId::STR_GUIDE_CONTROLS_TITLE, StrId::STR_GUIDE_CONTROLS_TOUCH_BODY},
#else
    {StrId::STR_GUIDE_CONTROLS_TITLE, StrId::STR_GUIDE_CONTROLS_BODY},
#endif
#if FREEINK_CAP_TOUCH
    {StrId::STR_GUIDE_IMAGES_TITLE, StrId::STR_GUIDE_IMAGES_TOUCH_BODY},
#else
    {StrId::STR_GUIDE_IMAGES_TITLE, StrId::STR_GUIDE_IMAGES_BODY},
#endif
    {StrId::STR_GUIDE_STATS_TITLE, StrId::STR_GUIDE_STATS_BODY},
    {StrId::STR_GUIDE_SLEEP_TITLE, StrId::STR_GUIDE_SLEEP_BODY},
    {StrId::STR_GUIDE_BT_SETUP_TITLE, StrId::STR_GUIDE_BT_SETUP_BODY},
    {StrId::STR_GUIDE_BT_USE_TITLE, StrId::STR_GUIDE_BT_USE_BODY},
};
const size_t ITEM_COUNT = sizeof(ITEMS) / sizeof(ITEMS[0]);

bool shouldShow() { return APP_STATE.kpReleaseNotesSeen < RELEASE_NOTES_REVISION; }

void markSeen() {
  if (APP_STATE.kpReleaseNotesSeen >= RELEASE_NOTES_REVISION) return;
  APP_STATE.kpReleaseNotesSeen = RELEASE_NOTES_REVISION;
  APP_STATE.saveToFile();
}

}  // namespace ReleaseNotes
