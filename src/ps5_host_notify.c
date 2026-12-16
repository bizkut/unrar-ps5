/* Host test stub for the PS5 notification syscall: prints to stdout. */
#include <stdio.h>
#include <stddef.h>
typedef struct notify_request { char unused[45]; char message[3075]; } notify_request_t;
int sceKernelSendNotificationRequest(int a, notify_request_t *req, size_t size, int b)
{
  (void)a; (void)size; (void)b;
  printf("[NOTIFY] %s\n", req->message);
  fflush(stdout);
  return 0;
}
