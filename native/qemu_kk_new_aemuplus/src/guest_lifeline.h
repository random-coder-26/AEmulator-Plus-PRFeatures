#ifndef GUEST_LIFELINE_H
#define GUEST_LIFELINE_H
/* Exit when the app process that owns this guest is gone (GUEST_VM_OWNER=<pid>-<starttime>;). */
void guest_lifeline_start(void);
#endif
