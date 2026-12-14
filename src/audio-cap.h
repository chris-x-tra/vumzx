#ifndef AUDIO_CAP_H
#define AUDIO_CAP_H

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <pthread.h>

#define SPECTRUM_BANDS 15

struct pipewire_data {
    struct pw_main_loop *loop;
    struct pw_stream *stream;
    struct spa_audio_info format;

    struct audio_data *audio;
};

struct audio_data {
    int n_channels;

    float audio_out_buffer[2];
    float audio_out_buffer_prev[2];

    float peak[2];
    float fall[2];
    float mem[2];

    /* Seven spectrum bands, in dBFS. */
    float spectrum_db[SPECTRUM_BANDS];

    double noise_reduction;
    double framerate;

    pthread_mutex_t lock;

    int terminate;
    int debug;
    int color_theme;
};

void *input_pipewire(void *audiodata);

#endif /* AUDIO_CAP_H */
