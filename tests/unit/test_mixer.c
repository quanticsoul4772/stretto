/* Unit tests for mixer.c (render_chunk). */
#include "test.h"
#include "../../mixer.h"
#include "../../gen.h"
#include "../../voice.h"
#include "../../effects.h"
#include <stdint.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define ensure_init() test_init_synth()

static int has_sound(const int16_t *b) {
    for (int i = 0; i < BUFFER_FRAMES * 2; i++) if (b[i]) return 1;
    return 0;
}

/* Some seeds begin with silence, 293 with four seconds of it. Live, the
   first buffer is the first one with something in it, and it is the
   same as in a render. First in this file, for a fresh synth. */
TEST(render_first_skips_a_silent_start) {
    static int16_t want[BUFFER_FRAMES * 2], got[BUFFER_FRAMES * 2];
    int fd[2], silent = 0;
    voice_pool_init();
    gen_seed(293);
    gen_init();
    effects_init();
    int piped = pipe(fd) == 0;
    ASSERT_TRUE(piped);
    if (!piped) return;
    pid_t p = fork();
    if (p == 0) {
        alarm(30);
        while (render_chunk(want, BUFFER_FRAMES), !has_sound(want)) silent++;
        _exit(write(fd[1], &silent, sizeof silent) != sizeof silent ||
              write(fd[1], want, sizeof want) != sizeof want);
    }
    close(fd[1]);                       /* a dead child ends the reads */
    ASSERT_TRUE(p > 0);
    ASSERT_EQ(read(fd[0], &silent, sizeof silent), sizeof silent);
    ASSERT_EQ(read(fd[0], want, sizeof want), sizeof want);
    close(fd[0]);
    if (p > 0) waitpid(p, NULL, 0);
    ASSERT_TRUE(silent > 100);
    render_first(got, BUFFER_FRAMES);
    ASSERT_TRUE(has_sound(got));
    ASSERT_EQ(memcmp(got, want, sizeof want), 0);
}

TEST(render_chunk_produces_audio) {
    /* Render 1 second; expect at least some non-zero output. */
    ensure_init();
    static int16_t buf[BUFFER_FRAMES * 2];
    /* Skip a few buffers so envelopes have a chance to ramp up. */
    for (int b = 0; b < 4; b++) render_chunk(buf, BUFFER_FRAMES);
    int32_t peak = 0;
    for (int i = 0; i < BUFFER_FRAMES * 2; i++) {
        int32_t a = buf[i] < 0 ? -buf[i] : buf[i];
        if (a > peak) peak = a;
    }
    ASSERT_TRUE(peak > 100);
}

TEST(render_chunk_output_is_stereo) {
    /* Channels should generally differ because of per-voice pan
       and LFO modulation. Over a 1-second window L vs R should not
       be byte-identical. */
    ensure_init();
    static int16_t buf[BUFFER_FRAMES * 2];
    for (int b = 0; b < 4; b++) render_chunk(buf, BUFFER_FRAMES);
    int identical = 1;
    for (int i = 0; i < BUFFER_FRAMES; i++) {
        if (buf[2 * i] != buf[2 * i + 1]) { identical = 0; break; }
    }
    ASSERT_FALSE(identical);
}

TEST(render_chunk_handles_short_buffers) {
    /* Small frame counts must not crash or read past the buffer. */
    ensure_init();
    int16_t small[16];
    render_chunk(small, 8);
    /* Just reaching here = pass. */
    ASSERT_TRUE(1);
}

int main(void) {
    return RUN_ALL();
}
