// The splash screen of the graphical menu
#include "menu_gfx.h"
#if FRENS_GFX_MENU
#include "splash_picture.h"
#include "metadata_code.h"
#include "repo_code.h"

void splashPage(MenuGfx::Splash &page)
{
    static const MenuGfx::Credit credits[] = {
        {"Based on", "MAME, ares (L0 table)"},
        {"68000", "Karl Stenerud"},
        {"YM2610", "MAME, Aaron Giles"},
        {"Neo Geo CD", "Geolith"},
        {"Pico port", "@frenskefrens"},
        {"HDMI driver", "fliperama86"},
        {"NES/WII controllers", "@PaintYourDragon"},
        {nullptr, "@adafruit"},
    };
    page.picture = &splashPicture;
    page.clip = &splashPictureClip;
    page.title = "Pico-NeoGeo";
    page.subtitle = "AES, MVS and CD";
    page.credits = credits;
    page.creditCount = sizeof(credits) / sizeof(credits[0]);
    page.link = "github.com/PicoPlus-devel/pico-neogeo";
    page.metadata = &metadataCode;
    page.repo = &repoCode;
}
#endif
