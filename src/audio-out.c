
#include "audio-out.h"

#include <ncurses.h>
#include <stdio.h>
#include <string.h>

#define DB_FLOOR       (-60.0f)
#define GREEN_LIMIT    (-25.0f)
#define YELLOW_LIMIT   (-10.0f)

static const char *spectrum_labels[SPECTRUM_BANDS] = {
    "25 Hz",
    "40 Hz",
    "63 Hz",
    "100 Hz",
    "160 Hz",
    "250 Hz",
    "400 Hz",
    "630 Hz",
    "1 kHz",
    "1.6 kHz",
    "2.5 kHz",
    "4 kHz",
    "6.3 kHz",
    "10 kHz",
    "16 kHz"
};

static float clamp_db(float db)
{
    if (db < DB_FLOOR)
        return DB_FLOOR;

    if (db > 0.0f)
        return 0.0f;

    return db;
}

static int db_to_columns(float db, int width)
{
    float normalized;
    int columns;

    if (width <= 0)
        return 0;

    normalized = (clamp_db(db) - DB_FLOOR) /
                 (0.0f - DB_FLOOR);

    columns = (int)(normalized * width + 0.5f);

    if (columns < 0)
        columns = 0;

    if (columns > width)
        columns = width;

    return columns;
}

void init_ncurses(void)
{
    initscr();

    raw();
    cbreak();
    noecho();

    keypad(stdscr, TRUE);
    nodelay(stdscr, TRUE);

    curs_set(0);

    if (has_colors()) {
        start_color();
        use_default_colors();

        init_pair(1, COLOR_GREEN, -1);
        init_pair(2, COLOR_YELLOW, -1);
        init_pair(3, COLOR_RED, -1);
        init_pair(4, COLOR_MAGENTA, -1);
        init_pair(5, COLOR_BLUE, -1);
        init_pair(6, COLOR_WHITE, -1);
    }

    leaveok(stdscr, TRUE);

    erase();
    refresh();
}

/*
 * Select the color for a meter segment.
 */
static int meter_color(const struct audio_data *audio, float db)
{
    if (audio->color_theme >= 1 && audio->color_theme <= 5)
        return audio->color_theme;

    if (db >= YELLOW_LIMIT)
        return 3;

    if (db >= GREEN_LIMIT)
        return 2;

    return 1;
}

/*
 * Draw one horizontal VU meter channel.
 */
static void draw_channel(int row,
                         int label_width,
                         int bar_width,
                         const char *label,
                         float db,
                         const struct audio_data *audio)
{
    int filled = db_to_columns(db, bar_width);
    int i;

    mvprintw(row, 1, "%-*s", label_width, label);
    mvaddch(row, label_width + 2, '[');

    for (i = 0; i < bar_width; ++i) {
        int x = label_width + 3 + i;

        if (i < filled) {
            float segment_db =
                DB_FLOOR + ((float)(i + 1) / bar_width) * 60.0f;

            int color = meter_color(audio, segment_db);

            if (has_colors())
                attron(COLOR_PAIR(color) | A_BOLD);

            mvaddch(row, x, '#');

            if (has_colors())
                attroff(COLOR_PAIR(color) | A_BOLD);
        } else {
            if (has_colors())
                attron(COLOR_PAIR(6));

            mvaddch(row, x, '-');

            if (has_colors())
                attroff(COLOR_PAIR(6));
        }
    }

    mvaddch(row, label_width + 3 + bar_width, ']');

    mvprintw(
        row,
        label_width + 5 + bar_width,
        "%6.1f dB",
        db
    );
}

/*
 * Draw one spectrum band.
 */
static void draw_spectrum_row(int row,
                              const char *label,
                              float db,
                              int bar_width,
                              const struct audio_data *audio)
{
    int filled;
    int i;

    filled = db_to_columns(db, bar_width);

    mvprintw(row, 2, "%-8s", label);
    mvaddch(row, 11, '[');

    for (i = 0; i < bar_width; ++i) {
        int x = 12 + i;

        if (i < filled) {
            float segment_db =
                DB_FLOOR + ((float)(i + 1) / bar_width) * 60.0f;

            int color = meter_color(audio, segment_db);

            if (has_colors())
                attron(COLOR_PAIR(color) | A_BOLD);

            mvaddch(row, x, '#');

            if (has_colors())
                attroff(COLOR_PAIR(color) | A_BOLD);
        } else {
            if (has_colors())
                attron(COLOR_PAIR(6));

            mvaddch(row, x, '-');

            if (has_colors())
                attroff(COLOR_PAIR(6));
        }
    }

    mvaddch(row, 12 + bar_width, ']');

    mvprintw(
        row,
        14 + bar_width,
        "%6.1f dB",
        db
    );
}

/*
 * Main display function.
 */
void draw_vumeter_data(const struct audio_data *audio)
{
    int height;
    int width;

    const int label_width = 5;

    int bar_width;
    int spectrum_bar_width;

    int band;

    float left_db;
    float right_db;

    float spectrum[SPECTRUM_BANDS];

    getmaxyx(stdscr, height, width);

    if (height <= 0 || width <= 0)
        return;

    /*
     * Take a consistent snapshot of the audio values.
     */
    pthread_mutex_lock((pthread_mutex_t *)&audio->lock);

    left_db = audio->audio_out_buffer[0];
    right_db = audio->audio_out_buffer[1];

    for (band = 0; band < SPECTRUM_BANDS; ++band)
        spectrum[band] = audio->spectrum_db[band];

    pthread_mutex_unlock((pthread_mutex_t *)&audio->lock);

    left_db = clamp_db(left_db);
    right_db = clamp_db(right_db);

    erase();

    /*
     * Minimum terminal size:
     * 25 rows x 65 columns.
     */
    if (height < 25 || width < 65) {
        mvprintw(
            0,
            0,
            "VUMZ: terminal too small (need at least 65x25)"
        );

        refresh();
        return;
    }

    /*
     * Header.
     */
    mvprintw(
        0,
        2,
        "V U M Z   |   S T E R E O   M O N I T O R"
    );

    mvhline(1, 1, ACS_HLINE, width - 2);

    /*
     * Stereo VU meter.
     */
    bar_width = width - (label_width + 5) - 10;

    if (bar_width < 8)
        bar_width = 8;

    mvprintw(2, 2, "LEVEL");

    mvprintw(2, label_width + 3, "-60 dB");

    mvprintw(
        2,
        label_width + 3 + bar_width / 2 - 2,
        "-30"
    );

    mvprintw(
        2,
        label_width + 3 + (bar_width * 5) / 6 - 2,
        "-10"
    );

    mvprintw(
        2,
        label_width + 3 + bar_width - 3,
        "0 dB"
    );

    draw_channel(
        3,
        label_width,
        bar_width,
        "LEFT",
        left_db,
        audio
    );

    draw_channel(
        4,
        label_width,
        bar_width,
        "RIGHT",
        right_db,
        audio
    );

    mvhline(5, 1, ACS_HLINE, width - 2);

    mvprintw(
        6,
        2,
        "Attack: instant   Release: 220 ms"
    );

    /*
     * Spectrum analyzer.
     */
    mvhline(7, 1, ACS_HLINE, width - 2);

    mvprintw(
        8,
        2,
        "S P E C T R U M   |   15 - B A N D"
    );

    spectrum_bar_width = width - 23;

    if (spectrum_bar_width < 8)
        spectrum_bar_width = 8;

    for (band = 0; band < SPECTRUM_BANDS; ++band) {
        draw_spectrum_row(
            9 + band,
            spectrum_labels[band],
            spectrum[band],
            spectrum_bar_width,
            audio
        );
    }

    mvhline(24, 1, ACS_HLINE, width - 2);

    mvprintw(
        25,
        2,
        "Spectrum: RMS dBFS   |   q: quit"
    );

    /*
     * Optional debug information.
     */
    if (audio->debug) {
        if (height > 27)
            mvprintw(
                27,
                2,
                "Noise reduction: %.2f",
                audio->noise_reduction
            );

        if (height > 28)
            mvprintw(
                28,
                2,
                "Color theme: %d",
                audio->color_theme
            );
    }

    refresh();
}

void cleanup_ncurses(void)
{
    endwin();
}

