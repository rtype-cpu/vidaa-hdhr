/* The HDHomeRun's control protocol: read and change a tuner's settings.
 *
 * Besides its web addresses an HDHomeRun answers on TCP port 65001 to small requests that get or set
 * a named value ("/tuner1/status", "/tuner1/filter" ...). Live TV needs it for one thing: asking the
 * tuner that is already playing a channel to also pass on the broadcaster's programme information
 * (packet number 0x12), which the box leaves out of an ordinary channel stream. With that, now-and-next
 * and the schedule come out of the stream the viewer is watching, and no second tuner has to be
 * borrowed. docs/hdhomerun-control.md describes the tuner's lock and what the control port accepts.
 *
 * Written from the description of the packet format in Silicondust's published headers; none of their
 * code is used. Each call opens a connection, asks once and closes. No memory is allocated.
 */
#ifndef LIVETV_HDHRCTL_H
#define LIVETV_HDHRCTL_H

#include <stddef.h>

#define HDHRCTL_PORT 65001

/* Reads the value called `name` from the HDHomeRun at `host` (an IPv4 address as text).
 * Returns 0 and the value in `out`; 1 if the HDHomeRun answered with an error (its text is in `out`);
 * -1 if it could not be reached or did not answer within `timeout_ms`. */
int hdhrctl_get(const char *host, const char *name, char *out, size_t room, int timeout_ms);

/* Sets `name` to `value`. `lock` is the tuner's lock key if we set one ourselves, else 0. Returns as
 * hdhrctl_get; on success `out` holds the value the HDHomeRun now reports. */
int hdhrctl_set(const char *host, const char *name, const char *value, unsigned long lock,
                char *out, size_t room, int timeout_ms);

/* Asks a tuner that is serving a stream to pass further packet numbers as well as the ones it passes
 * now. `tuner` is its name as the stream's "X-HDHomeRun-Resource" header gives it ("tuner1").
 *
 * The stream holds the tuner's lock, so the lock is forced open first; the filter is then set; and the
 * tuner is locked again with `key`, a number of the caller's choosing (not 0). All three steps are
 * needed (docs/hdhomerun-control.md): without the first the set is refused, and without the last the
 * box hands this tuner to the next request for a channel, cutting the stream off.
 *
 * **Whoever calls this must call hdhrctl_release() with the same key when the stream ends.** A lock
 * left on keeps the idle tuner from being given to anyone ("all tuners in use") until it is released.
 *
 * Returns 0 if the tuner now passes them (also when it did already: then nothing is changed and no lock
 * of ours is set); 1 if the HDHomeRun refused (its words are in `message`); -1 if it could not be
 * reached. At most four exchanges, each given `timeout_ms`: with 350 the call cannot take over 1.5 s. */
int hdhrctl_add_pids(const char *host, const char *tuner, const unsigned *pids, int count,
                     unsigned long key, char *message, size_t room, int timeout_ms);

/* Takes our lock off a tuner again, with the key it was set with. Returns 0 if the tuner is then
 * unlocked, 1 if it is still locked (the wrong key: the box gives no error for that), -1 if unreachable. */
int hdhrctl_release(const char *host, const char *tuner, unsigned long key, int timeout_ms);

/* For a start after an unclean end: looks at tuners 0 to `tuners` - 1 and forces open any lock that was
 * set from this machine's own address on a tuner that is sending to nobody. Locks set from other
 * addresses, and tuners that are streaming, are left alone. Returns how many were opened, or -1 if the
 * HDHomeRun could not be reached. */
int hdhrctl_release_stale(const char *host, int tuners, int timeout_ms);

#endif
