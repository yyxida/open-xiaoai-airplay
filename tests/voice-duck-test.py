"""Exercise the actual duck helper in the Shairport patch on a Linux host."""

import subprocess
import tempfile
from pathlib import Path


def main():
    patch = Path(__file__).resolve().parents[1] / "build/patches/0003-voice-duck.patch"
    additions = "\n".join(line[1:] for line in patch.read_text().splitlines()
                          if line.startswith("+") and not line.startswith("+++"))
    helpers = additions[additions.index("#define DUCK_UNITY"):additions.index("  uint32_t duck_gain")]
    source = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define RATE_FROM_ENCODED_FORMAT(format) (format)
static struct { unsigned current_output_configuration; } config = {48000};
''' + helpers + r'''
static void set_lease(unsigned percent, uint64_t deadline) {
    duck_expiry_lo = (uint32_t)deadline;
    duck_expiry_hi = (uint32_t)(deadline >> 32);
    duck_percent = percent;
}
int main(void) {
    assert(duck_sample_gain(2) == DUCK_UNITY);
    duck_enabled = 1;
    set_lease(20, duck_now_ms() + 3000);
    duck_begin_buffer();
    uint32_t previous = DUCK_UNITY;
    for (unsigned i = 0; i < 4800; i++) {
        uint32_t gain = duck_sample_gain(2);
        assert(gain <= previous && gain == duck_sample_gain(2));
        previous = gain;
    }
    assert(previous == 20 * DUCK_UNITY / 100);
    set_lease(20, 0);
    duck_begin_buffer();
    for (unsigned i = 0; i < 14400; i++) {
        uint32_t gain = duck_sample_gain(2);
        assert(gain >= previous && gain == duck_sample_gain(2));
        previous = gain;
    }
    assert(previous == DUCK_UNITY);
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "duck.c"
        binary = path.with_suffix("")
        path.write_text(source)
        subprocess.run(["cc", "-std=gnu99", "-O2", "-pthread", str(path), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print("voice-duck gain and ramp tests passed")


if __name__ == "__main__":
    main()
