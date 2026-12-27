/*********************************************************************/
/* menu.c - user menu for rockboy                                    */
/*                                                                   */
/* Note: this file only exposes one function: do_user_menu().        */
/*********************************************************************/

#include <errno.h>
#include "lib/helper.h"
#include "button.h"
#include "rockmacros.h"
#include "mem.h"
#include "save.h"
#include "rtc-gb.h"
#include "pcm.h"
#include "emu.h"
#include "loader.h"

#define SLOT_COUNT  50
#define DESC_SIZE   20

/* load/save state function declarations */
static void do_opt_menu(void);
static void do_slot_menu(bool is_load);
static void munge_name(char *buf, size_t bufsiz);

/* directory ROM save slots belong in */
#define STATE_DIR ROCKBOX_DIR "/rockboy"

/*
 * do_user_menu - create the user menu on the screen.
 *
 * Returns USER_MENU_QUIT if the user selected "quit", otherwise
 * returns zero.
 */
int do_user_menu(void) {
    bool done=false;
    int selected=0, ret=0;
    int result;
    int time = 0;

#if CONFIG_RTC
    time = rb->mktime(rb->get_time());
#endif

#if defined(HAVE_LCD_MODES) && (HAVE_LCD_MODES & LCD_MODE_PAL256)
    rb->lcd_set_mode(LCD_MODE_RGB565);
#endif

    backlight_use_settings();

    /* Clean out the button Queue */
    while (rb->button_get(false) != BUTTON_NONE)
        rb->yield();

    MENUITEM_STRINGLIST(menu, "Rockboy", NULL,
                        "Resume", "Save", "Load",
                        "Settings", "Restart", "Quit");

    rockboy_pcm_init();
    save_before_menu();

    while(!done)
    {
        result = rb->do_menu(&menu, &selected, NULL, false);

        switch (result)
        {
            case 0: /* Resume: back to the game */
                done=true;
                break;
            case 1: /* Save: to a slot */
                do_slot_menu(false);
                break;
            case 2: /* Load: from a slot */
                do_slot_menu(true);
                break;
            case 3: /* Settings */
                do_opt_menu();
                break;
            case 4: /* Restart */
                if (rb->yesno_pop("Start the game again?"))
                {
                    emu_reset();
                    done=true;
                }
                break;
            case 5: /* Quit: the place to go on from is saved when the plugin ends */
                ret = USER_MENU_QUIT;
                done=true;
                break;
            default:
                done=true;
                break;
        }
    }

    rb->lcd_setfont(FONT_SYSFIXED); /* Reset the font */
    rb->lcd_clear_display(); /* Clear display for screen size changes */
#ifdef HAVE_LCD_SCANOUT
    rb->lcd_update(); /* the game only draws its own part */
#endif

    /* Keep the RTC in sync */
#if CONFIG_RTC
    time = (rb->mktime(rb->get_time()) - time) * 60;
#endif
    while (time-- > 0) rtc_tick();

#if defined(HAVE_LCD_MODES) && (HAVE_LCD_MODES & LCD_MODE_PAL256)
    rb->lcd_set_mode(LCD_MODE_PAL256);
#endif

    /* ignore backlight time out */
    backlight_ignore_timeout();

    return ret;
}

/*
 * munge_name - munge a string into a filesystem-safe name
 */
static void munge_name(char *buf, const size_t bufsiz) {
    unsigned int i, max;

    /* check strlen */
    max = strlen(buf);
    max = (max < bufsiz) ? max : bufsiz;

    /* iterate over characters and munge them (if necessary) */
    for (i = 0; i < max; i++)
        if (!isalnum(buf[i]))
            buf[i] = '_';
}

/*
 * build_slot_path - build a path to an slot state file for this rom
 *
 * Note: uses rom.name.  Is there a safer way of doing this?  Like a ROM
 * checksum or something like that?
 */
static void build_slot_path(char *buf, size_t bufsiz, int slot_id) {
    char name_buf[17];

    /* munge state file name */
    strlcpy(name_buf, rom.name, sizeof(name_buf));
    munge_name(name_buf, strlen(name_buf));

    /* glom the whole mess together */
    snprintf(buf, bufsiz, "%s/%s-%d.rbs", STATE_DIR, name_buf, slot_id + 1);
}

/*
 * do_file - load or save game data in the given file
 *
 * Returns true on success and false on failure.
 *
 * @desc is a brief user-provided description of the state.
 * If no description is provided, set @desc to NULL.
 *
 */
static bool do_file(char *path, char *desc, bool is_load) {
    char desc_buf[DESC_SIZE];
    char tmp[300];
    int fd, file_mode;

    /* set file mode */
    file_mode = is_load ? O_RDONLY : (O_WRONLY | O_CREAT | O_TRUNC);

    /* a save goes to a new file first, renamed over the old one at the end */
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    /* attempt to open file descriptor here */
    if ((fd = open(is_load ? path : tmp, file_mode, 0666)) < 0)
        return false;

    /* load/save state */
    if (is_load)
    {
        /* a slot of the wrong size is refused before the game is touched */
        if ((long)lseek(fd, 0, SEEK_END) != (long)sizeof(desc_buf) + sn_size())
        {
            close(fd);
            return false;
        }
        lseek(fd, 0, SEEK_SET);

        /* load description */
        read(fd, desc_buf, sizeof(desc_buf));

        /* load state: if it fails part way the game starts again from its save */
        if (loadstate(fd) != 0)
        {
            close(fd);
            reload_save();
            return false;
        }

        /* print out a status message so the user knows the state loaded */
        rb->splashf(HZ * 1, "Loaded state from \"%s\"", path);
    }
    else
    {
        /* build description buffer */
        memset(desc_buf, 0, sizeof(desc_buf));
        if (desc)
            strlcpy(desc_buf, desc, sizeof(desc_buf));

        /* save state */
        write(fd, desc_buf, sizeof(desc_buf));
        savestate(fd);
        /* a short write must not replace the old slot */
        if ((long)lseek(fd, 0, SEEK_END) != (long)sizeof(desc_buf) + sn_size())
        {
            close(fd);
            rb->remove(tmp);
            return false;
        }
    }

    /* close file descriptor: a failed close may mean a short write */
    if (close(fd) < 0 || (!is_load && rb->rename(tmp, path) < 0))
    {
        rb->remove(tmp);
        return false;
    }

    /* return true (for success) */
    return true;
}

/*
 * get information on the given slot
 */
static void slot_info(char *info_buf, size_t info_bufsiz, int slot_id,
                        bool number) {
    char buf[256];
    int fd;

    /* get slot file path */
    build_slot_path(buf, sizeof(buf), slot_id);

    /* attempt to open slot */
    if ((fd = open(buf, O_RDONLY)) >= 0)
    {
        /* this slot has a some data in it, read it */
        if (read(fd, buf, DESC_SIZE) == DESC_SIZE)
        {
            buf[DESC_SIZE] = '\0';
            strlcpy(info_buf, buf, info_bufsiz);
        }
        else if(number)
            strlcpy(info_buf, "ERROR", info_bufsiz);

        close(fd);
    }
    else if(number)
    {
        /* if we couldn't open the file, then the slot is empty */
        strlcpy(info_buf, "<Empty>", info_bufsiz);
    }
}

/*
 * do_slot - load or save game data in the given slot
 *
 * Returns true on success and false on failure.
 */
static bool do_slot(int slot_id, bool is_load) {
    char path_buf[256], desc_buf[DESC_SIZE];

    /* build slot filename, clear desc buf */
    build_slot_path(path_buf, sizeof(path_buf), slot_id);
    memset(desc_buf, 0, sizeof(desc_buf));

    /* if we're saving to a slot, then get a brief description */
    if (!is_load)
    {
        slot_info(desc_buf, sizeof(desc_buf), slot_id, false);
        if ( rb->kbd_input(desc_buf, sizeof(desc_buf), NULL) < 0 )
            return false;
        if ( !strlen(desc_buf) )
            strlcpy(desc_buf, "Untitled", sizeof(desc_buf));
    }

    /* load/save file */
    if (do_file(path_buf, desc_buf, is_load))
        return true;
    if (is_load)
        rb->splash(HZ*2, "This slot could not be read");
    else if (errno != EROFS) /* else the core has said so */
        rb->splash(HZ*2, "Could not save");
    return false;
}

/*
 * slot_get_name
 */
static const char* slot_get_name(int selected_item, void * data,
                                 char * buffer, size_t buffer_len)
{
    const char (*items)[DESC_SIZE] = data;
    snprintf(buffer, buffer_len, "%d. %s",
                selected_item + 1, items[selected_item]);
    return buffer;
}

/*
 * list_action_callback
 */
static int list_action_callback(int action, struct gui_synclist *lists)
{
    (void) lists;
    if (action == ACTION_STD_OK)
        return ACTION_STD_CANCEL;
    return action;
}

/*
 * do_slot_menu - prompt the user for a load/save memory slot
 */
static void do_slot_menu(bool is_load) {
    bool done=false;
    char items[SLOT_COUNT + 1][DESC_SIZE];
    int result;
    int i;
    int count = SLOT_COUNT;
    bool old = is_load && old_sn_ok();
    struct simplelist_info info;

    /* create menu items; the owner's old save is the last one when it is there */
    for (i = 0; i < SLOT_COUNT; i++)
        slot_info(items[i], sizeof(*items), i, true);
    if (old)
    {
        strlcpy(items[SLOT_COUNT], "Old save", sizeof(items[0]));
        count++;
    }

    rb->simplelist_info_init(&info, NULL, count, (void *)items);
    info.get_name = slot_get_name;
    info.action_callback = list_action_callback;

    while(!done)
    {
        if(rb->simplelist_show_list(&info))
            break;

        result = info.selection;
        if (result<SLOT_COUNT && result >= 0 )
            done = do_slot(result, is_load);
        else if (old && result == SLOT_COUNT)
            /* No: back to the list, nothing changed */
            done = rb->yesno_pop("Replace the current save?") &&
                   old_sn_load() == 0;
        else
            done = true;
    }
}

static void do_opt_menu(void)
{
    bool done=false;
    int selected=0;
    int result;

    static const struct opt_items onoff[2] = {
        { "Off", -1 },
        { "On" , -1 },
    };
    static const char * const on_off[2] = { "Off", "On" };
    static const char * const stats_name[3] = { "Off", "Short", "Full" };
    static const struct opt_items stats[3] = {
        { "Off", -1 },
        { "Short" , -1 },
        { "Full" , -1 },
    };
    static const struct opt_items frameskip[]= {
        { "0 Max", -1 },
        { "1 Max", -1 },
        { "2 Max", -1 },
        { "3 Max", -1 },
        { "4 Max", -1 },
        { "5 Max", -1 },
        { "6 Max", -1 },
        { "7 Max", -1 },
        { "8 Max", -1 },
        { "9 Max", -1 },
        { "10 Max", -1 },
        { "11 Max", -1 },
        { "12 Max", -1 },
        { "13 Max", -1 },
        { "14 Max", -1 },
        { "15 Max", -1 },
        { "16 Max", -1 },
        { "17 Max", -1 },
        { "18 Max", -1 },
        { "19 Max", -1 },
        { "20 Max", -1 },
    };

#ifdef HAVE_LCD_COLOR
    static const struct opt_items rotate[] = {
        { "No rotation", -1 },
        { "Rotate Right" , -1 },
        { "Rotate Left" , -1 },
    };
    static const char * const rotate_name[3] = { "No rotation", "Rotate Right", "Rotate Left" };
    static const struct opt_items scaling[]= {
        { "Scaled", -1 },
        { "Scaled - Maintain Ratio", -1 },
#if (LCD_WIDTH>=160) && (LCD_HEIGHT>=144)
        { "Unscaled", -1 },
#endif
    };
    static const struct opt_items palette[]= {
        { "Brown (Default)", -1 },
        { "Gray", -1 },
        { "Light Gray", -1 },
        { "Multi-Color 1", -1 },
        { "Multi-Color 2", -1 },
        { "Adventure Island", -1 },
        { "Adventure Island 2", -1 },
        { "Balloon Kid", -1 },
        { "Batman", -1 },
        { "Batman: Return of Joker", -1 },
        { "Bionic Commando", -1 },
        { "Castlvania Adventure", -1 },
        { "Donkey Kong Land", -1 },
        { "Dr. Mario", -1 },
        { "Kirby", -1 },
        { "Metroid", -1 },
        { "Zelda", -1 },
    };
#endif

    /* each line shows its current value: the labels are made before each showing */
    char lab[7][40];
    MENUITEM_STRINGLIST(menu, "Settings", NULL,
                        "Max frameskip", "Sound", "Volume",
                        "Stats",
#ifdef HAVE_LCD_COLOR
                        "Screen size", "Screen rotate", "Palette",
#endif
                        );
    options.dirty=1; /* Assume that the settings have been changed */
    struct viewport *parentvp = NULL;
    const struct settings_list* vol = rb->find_setting(&rb->global_status->volume);

    while(!done)
    {
        snprintf(lab[0], sizeof(lab[0]), "Max frameskip: %d", options.maxskip);
        snprintf(lab[1], sizeof(lab[1]), "Sound: %s", on_off[options.sound ? 1 : 0]);
        snprintf(lab[3], sizeof(lab[3]), "Stats: %s", stats_name[options.showstats % 3]);
        menu_[0] = lab[0];
        menu_[1] = lab[1];
        menu_[3] = lab[3];
#ifdef HAVE_LCD_COLOR
        snprintf(lab[4], sizeof(lab[4]), "Screen size: %s",
                 (const char *)scaling[options.scaling % (int)(sizeof(scaling)/sizeof(*scaling))].string);
        snprintf(lab[5], sizeof(lab[5]), "Screen rotate: %s", rotate_name[options.rotate % 3]);
        snprintf(lab[6], sizeof(lab[6]), "Palette: %s",
                 (const char *)palette[options.pal % (int)(sizeof(palette)/sizeof(*palette))].string);
        menu_[4] = lab[4];
        menu_[5] = lab[5];
        menu_[6] = lab[6];
#endif
        result = rb->do_menu(&menu, &selected, NULL, false);

        switch (result)
        {
            case 0: /* Frameskip */
                rb->set_option("Max Frameskip", &options.maxskip, RB_INT, frameskip,
                    sizeof(frameskip)/sizeof(*frameskip), NULL );
                break;
            case 1: /* Sound */
                if(options.sound>1) options.sound=1;
                rb->set_option("Sound", &options.sound, RB_INT, onoff, 2, NULL );
                if(options.sound) sound_dirty();
                break;
            case 2: /* Volume */
                rb->option_screen((struct settings_list*)vol, parentvp, false, "Volume");
                break;
            case 3: /* Stats */
                rb->set_option("Stats", &options.showstats, RB_INT, stats, 3, NULL );
                break;
#ifdef HAVE_LCD_COLOR
            case 4: /* Screen Size */
                rb->set_option("Screen Size", &options.scaling, RB_INT, scaling,
                    sizeof(scaling)/sizeof(*scaling), NULL );
                setvidmode();
                break;
            case 5: /* Screen rotate */
                rb->set_option("Screen Rotate", &options.rotate, RB_INT, rotate,
                    sizeof(rotate)/sizeof(*rotate), NULL );
                setvidmode();
                break;
            case 6: /* Palette */
                rb->set_option("Set Palette", &options.pal, RB_INT, palette, 17, NULL );
                set_pal();
                break;
#endif
            default:
                done=true;
                break;
        }
    }
}
