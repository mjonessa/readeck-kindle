/* Phone setup page: while the Server screen is open, the Kindle serves a tiny form on
 * http://<kindle-ip>:8080 so the address and token can be typed on a phone. */
#ifndef RK_SETUPD_H
#define RK_SETUPD_H

#include <stdbool.h>
#include <stddef.h>

int  setupd_start(int port);  /* returns listening fd or -1 */
void setupd_stop(void);
int  setupd_fd(void);          /* the fd to watch: the open connection, else the listening socket */
void setupd_tick(void);        /* drop a connection that didn't send its request in time */
/* Call when setupd_fd() is readable: accepts, reads what has arrived, and answers once the request
 * is complete (never blocks). Re-watch setupd_fd() afterwards. Returns true when the phone
 * submitted values (copied out). */
/* pin: the code shown on the Kindle; the form must repeat it */
bool setupd_serve(const char* current_server, const char* pin, char* server, size_t sn, char* token, size_t tn);

#endif
