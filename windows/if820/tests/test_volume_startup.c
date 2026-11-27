// SPDX-License-Identifier: GPL-3.0-only
#include <stdio.h>
#include "volume_startup.h"
#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

int main(void) {
    volume_startup_t volume;
    volume_startup_reset(&volume, true);
    CHECK(volume.confirmed == -1);
    CHECK(volume_startup_notification(&volume, 64, false)); // initial INTERIM
    CHECK(volume.pending && volume.confirmed == 64);
    CHECK(volume_startup_begin(&volume));
    CHECK(volume_startup_sent(&volume, false, true)); // capabilities still busy
    CHECK(volume.confirmed == 64);
    CHECK(volume_startup_begin(&volume));
    CHECK(!volume_startup_sent(&volume, true, false));
    CHECK(volume.awaiting && !volume.pending && volume.confirmed == 64);
    CHECK(!volume_startup_begin(&volume)); // queued is not a reason to resend
    CHECK(volume_startup_response(&volume, true, 127));
    CHECK(volume.confirmed == 127 && !volume.awaiting);
    CHECK(volume_startup_notification(&volume, 70, true)); // earbud gesture wins
    CHECK(volume.confirmed == 70 && !volume_startup_begin(&volume));

    volume_startup_reset(&volume, true);
    for (unsigned i = 0; i < VOLUME_STARTUP_MAX_ATTEMPTS; i++) {
        CHECK(volume_startup_begin(&volume));
        CHECK(volume_startup_sent(&volume, false, true) == (i + 1 < VOLUME_STARTUP_MAX_ATTEMPTS));
    }
    CHECK(!volume_startup_begin(&volume) && volume.confirmed == -1);

    volume_startup_reset(&volume, true);
    CHECK(volume_startup_begin(&volume));
    CHECK(!volume_startup_sent(&volume, true, false));
    CHECK(!volume_startup_response(&volume, false, 3)); // rejection error is not volume
    CHECK(volume.confirmed == -1 && !volume.pending && !volume.awaiting);
    CHECK(!volume_startup_response(&volume, true, 255));
    CHECK(!volume_startup_notification(&volume, 255, true));
    CHECK(volume.confirmed == -1);

    volume_startup_reset(&volume, true);
    CHECK(volume_startup_begin(&volume));
    CHECK(!volume_startup_sent(&volume, false, false)); // terminal local error
    CHECK(!volume_startup_begin(&volume));
    volume_startup_reset(&volume, true);
    CHECK(volume_startup_begin(&volume));
    CHECK(!volume_startup_sent(&volume, true, false));
    volume_startup_finish(&volume); // timeout: no blind resend or confirmation
    CHECK(!volume_startup_begin(&volume) && volume.confirmed == -1);

    volume_startup_reset(&volume, true);
    CHECK(volume_startup_notification(&volume, 50, true)); // user acts before retry
    CHECK(!volume_startup_begin(&volume));
    volume_startup_reset(&volume, true);
    volume_startup_finish(&volume); // PLAY/PAUSE cancels any startup retry
    CHECK(!volume_startup_begin(&volume));
    volume_startup_reset(&volume, true);
    CHECK(volume_startup_notification(&volume, 127, false)); // already unity
    CHECK(!volume_startup_begin(&volume));
    volume_startup_reset(&volume, false); // disconnect invalidates telemetry
    CHECK(volume.confirmed == -1 && !volume_startup_begin(&volume));
    volume_startup_reset(&volume, true); // next connection gets one new campaign
    CHECK(volume.attempts == 0 && volume_startup_begin(&volume));
    puts("Volume startup tests: PASS");
    return 0;
}
