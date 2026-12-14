
/*
 * PipeWire audio capture and analysis.
 */

#include "audio-cap.h"

#include <math.h>
#include <signal.h>
#include <stdint.h>

#define VU_RELEASE_SECONDS 0.2f
#define VU_FLOOR_DB        (-60.0f)

#define BAND_Q             2.0f
#define VUMZ_PI            3.14159265358979323846f

/*
 * 15 logarithmically distributed frequency bands.
 */
static const float band_frequencies[SPECTRUM_BANDS] = {
    25.0f,
    40.0f,
    63.0f,
    100.0f,
    160.0f,
    250.0f,
    400.0f,
    630.0f,
    1000.0f,
    1600.0f,
    2500.0f,
    4000.0f,
    6300.0f,
    10000.0f,
    16000.0f
};

/*
 * Second-order bandpass filter (biquad).
 */
struct biquad {
    float b0;
    float b1;
    float b2;
    float a1;
    float a2;

    float x1;
    float x2;
    float y1;
    float y2;

    int enabled;
};

/*
 * One filter bank per audio channel.
 */
static struct biquad band_filters[2][SPECTRUM_BANDS];

/*
 * Convert linear amplitude to dBFS.
 */
static float amplitude_to_db(float amplitude)
{
    if (amplitude <= 0.0f)
        return VU_FLOOR_DB;

    return 20.0f * log10f(amplitude);
}

/*
 * Analog-style envelope:
 * - attack is immediate;
 * - release is an exponential decay with a 200 ms time constant.
 */
static float smooth_db(float input_db,
                       float previous_db,
                       float delta_seconds)
{
    float input_amplitude;
    float previous_amplitude;
    float output_amplitude;

    if (input_db < VU_FLOOR_DB)
        input_db = VU_FLOOR_DB;

    if (input_db > 0.0f)
        input_db = 0.0f;

    if (previous_db < VU_FLOOR_DB)
        previous_db = VU_FLOOR_DB;

    if (previous_db > 0.0f)
        previous_db = 0.0f;

    input_amplitude = powf(10.0f, input_db / 20.0f);
    previous_amplitude = powf(10.0f, previous_db / 20.0f);

    if (input_amplitude >= previous_amplitude) {
        output_amplitude = input_amplitude;
    } else {
        float coefficient = expf(-delta_seconds /
                                 VU_RELEASE_SECONDS);

        output_amplitude = input_amplitude +
            (previous_amplitude - input_amplitude) * coefficient;
    }

    if (output_amplitude <= 0.001f)
        return VU_FLOOR_DB;

    return 20.0f * log10f(output_amplitude);
}

/*
 * Initialize a bandpass biquad.
 */
static void init_band_filter(struct biquad *filter,
                             float frequency,
                             float sample_rate)
{
    float omega;
    float sine;
    float cosine;
    float alpha;
    float a0;

    *filter = (struct biquad){ 0 };

    if (sample_rate <= 0.0f)
        return;

    /*
     * Leave some distance from the Nyquist frequency.
     */
    if (frequency >= sample_rate * 0.475f)
        return;

    omega = 2.0f * VUMZ_PI * frequency / sample_rate;
    sine = sinf(omega);
    cosine = cosf(omega);
    alpha = sine / (2.0f * BAND_Q);

    a0 = 1.0f + alpha;

    filter->b0 = alpha / a0;
    filter->b1 = 0.0f;
    filter->b2 = -alpha / a0;

    filter->a1 = (-2.0f * cosine) / a0;
    filter->a2 = (1.0f - alpha) / a0;

    filter->enabled = 1;
}

/*
 * Initialize all spectrum filters after PipeWire has negotiated
 * the actual sample rate.
 */
static void init_spectrum_filters(float sample_rate)
{
    unsigned int channel;
    unsigned int band;

    for (channel = 0; channel < 2; ++channel) {
        for (band = 0; band < SPECTRUM_BANDS; ++band) {
            init_band_filter(
                &band_filters[channel][band],
                band_frequencies[band],
                sample_rate
            );
        }
    }
}

/*
 * Process one sample through a biquad filter.
 */
static float process_band_filter(struct biquad *filter, float input)
{
    float output;

    if (!filter->enabled)
        return 0.0f;

    output = filter->b0 * input
           + filter->b1 * filter->x1
           + filter->b2 * filter->x2
           - filter->a1 * filter->y1
           - filter->a2 * filter->y2;

    filter->x2 = filter->x1;
    filter->x1 = input;

    filter->y2 = filter->y1;
    filter->y1 = output;

    return output;
}

/*
 * PipeWire process callback.
 */
static void on_process(void *userdata)
{
    struct pipewire_data *data = userdata;
    struct pw_buffer *b;
    struct spa_buffer *buf;

    float *samples;

    uint32_t n_channels;
    uint32_t n_samples;
    uint32_t n_frames;

    uint32_t frame;
    uint32_t channel;
    uint32_t band;

    float delta_seconds;

    float peak_amplitude[2] = { 0.0f, 0.0f };
    float band_energy[SPECTRUM_BANDS] = { 0.0f };
    float band_db[SPECTRUM_BANDS];

    if (data->audio->terminate == 1)
        pw_main_loop_quit(data->loop);

    if ((b = pw_stream_dequeue_buffer(data->stream)) == NULL) {
        pw_log_warn("out of buffers: %m");
        return;
    }

    buf = b->buffer;
    samples = buf->datas[0].data;

    if (samples == NULL || buf->datas[0].chunk == NULL) {
        pw_stream_queue_buffer(data->stream, b);
        return;
    }

    n_channels = data->format.info.raw.channels;

    if (n_channels == 0) {
        pw_stream_queue_buffer(data->stream, b);
        return;
    }

    n_samples = buf->datas[0].chunk->size / sizeof(float);

    if (n_samples < n_channels) {
        pw_stream_queue_buffer(data->stream, b);
        return;
    }

    n_frames = n_samples / n_channels;

    if (data->format.info.raw.rate > 0) {
        delta_seconds = (float)n_frames /
                        (float)data->format.info.raw.rate;
    } else {
        delta_seconds = 1.0f / 60.0f;
    }

    if (delta_seconds <= 0.0f || delta_seconds > 0.25f)
        delta_seconds = 1.0f / 60.0f;

    /*
     * Process samples.
     *
     * VU meter: peak detection.
     * Spectrum: RMS energy per band.
     */
    for (frame = 0; frame < n_frames; ++frame) {
        for (channel = 0; channel < n_channels && channel < 2;
             ++channel) {

            float sample = samples[frame * n_channels + channel];
            float absolute_sample = fabsf(sample);

            if (absolute_sample > peak_amplitude[channel])
                peak_amplitude[channel] = absolute_sample;

            for (band = 0; band < SPECTRUM_BANDS; ++band) {
                float filtered = process_band_filter(
                    &band_filters[channel][band],
                    sample
                );

                band_energy[band] += filtered * filtered;
            }
        }
    }

    /*
     * Calculate RMS and convert to dBFS.
     */
    for (band = 0; band < SPECTRUM_BANDS; ++band) {
        float rms;
        float sample_count = (float)n_frames *
                             (float)(n_channels < 2 ? 1 : 2);

        if (sample_count <= 0.0f)
            sample_count = 1.0f;

        rms = sqrtf(band_energy[band] / sample_count);
        band_db[band] = amplitude_to_db(rms);
    }

    /*
     * Update shared audio data.
     */
    pthread_mutex_lock(&data->audio->lock);

    for (channel = 0; channel < 2; ++channel) {
        float input_db;
        float previous_db;

        input_db = amplitude_to_db(peak_amplitude[channel]);

        previous_db = data->audio->audio_out_buffer_prev[channel];

        data->audio->audio_out_buffer[channel] =
            smooth_db(input_db, previous_db, delta_seconds);

        data->audio->audio_out_buffer_prev[channel] =
            data->audio->audio_out_buffer[channel];

        data->audio->peak[channel] = input_db;
        data->audio->fall[channel] = 0.0f;

        data->audio->mem[channel] =
            data->audio->audio_out_buffer[channel];
    }

    for (band = 0; band < SPECTRUM_BANDS; ++band) {
        data->audio->spectrum_db[band] =
            smooth_db(
                band_db[band],
                data->audio->spectrum_db[band],
                delta_seconds
            );
    }

    pthread_mutex_unlock(&data->audio->lock);

    pw_stream_queue_buffer(data->stream, b);
}

/*
 * PipeWire stream format callback.
 */
static void on_stream_param_changed(void *_data,
                                    uint32_t id,
                                    const struct spa_pod *param)
{
    struct pipewire_data *data = _data;

    if (param == NULL || id != SPA_PARAM_Format)
        return;

    if (spa_format_parse(param,
                         &data->format.media_type,
                         &data->format.media_subtype) < 0)
        return;

    if (data->format.media_type != SPA_MEDIA_TYPE_audio ||
        data->format.media_subtype != SPA_MEDIA_SUBTYPE_raw)
        return;

    spa_format_audio_raw_parse(param, &data->format.info.raw);

    init_spectrum_filters(
        (float)data->format.info.raw.rate
    );
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = on_stream_param_changed,
    .process = on_process,
};

/*
 * Signal handler.
 */
static void do_quit(void *userdata, int signal_number)
{
    struct pipewire_data *data = userdata;

    (void)signal_number;

    pw_main_loop_quit(data->loop);
    data->audio->terminate = 1;
}

/*
 * Main PipeWire capture thread.
 */
void *input_pipewire(void *audiodata)
{
    struct pipewire_data data = { 0, };

    const struct spa_pod *params[1];

    uint8_t buffer[1024];

    struct pw_properties *props;

    struct spa_pod_builder builder =
        SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));

    data.audio = (struct audio_data *)audiodata;

    /*
     * Initialize spectrum values to the noise floor.
     */
    {
        unsigned int band;

        pthread_mutex_lock(&data.audio->lock);

        for (band = 0; band < SPECTRUM_BANDS; ++band)
            data.audio->spectrum_db[band] = VU_FLOOR_DB;

        pthread_mutex_unlock(&data.audio->lock);
    }

    pw_init(0, 0);

    data.loop = pw_main_loop_new(NULL);

    if (data.loop == NULL) {
        data.audio->terminate = 1;
        return NULL;
    }

    pw_loop_add_signal(
        pw_main_loop_get_loop(data.loop),
        SIGINT,
        do_quit,
        &data
    );

    pw_loop_add_signal(
        pw_main_loop_get_loop(data.loop),
        SIGTERM,
        do_quit,
        &data
    );

    props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_CONFIG_NAME, "client-rt.conf",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Music",
        NULL
    );

    pw_properties_set(
        props,
        PW_KEY_STREAM_CAPTURE_SINK,
        "true"
    );

    data.stream = pw_stream_new_simple(
        pw_main_loop_get_loop(data.loop),
        "audio-capture",
        props,
        &stream_events,
        &data
    );

    params[0] = spa_format_audio_raw_build(
        &builder,
        SPA_PARAM_EnumFormat,
        &SPA_AUDIO_INFO_RAW_INIT(
            .format = SPA_AUDIO_FORMAT_F32
        )
    );

    pw_stream_connect(
        data.stream,
        PW_DIRECTION_INPUT,
        PW_ID_ANY,
        PW_STREAM_FLAG_AUTOCONNECT |
        PW_STREAM_FLAG_MAP_BUFFERS |
        PW_STREAM_FLAG_RT_PROCESS,
        params,
        1
    );

    pw_main_loop_run(data.loop);

    if (data.stream != NULL)
        pw_stream_destroy(data.stream);

    pw_main_loop_destroy(data.loop);

    pw_deinit();

    return NULL;
}
