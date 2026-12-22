#ifndef EOM_POINTER_LOCK_H
#define EOM_POINTER_LOCK_H

/* Keeps the macOS cursor inside the focused, viewable X11 window while
 * XQuartz is the frontmost application. Opt-in through EOM_POINTER_LOCK=1;
 * EOM_POINTER_LOCK_DEBUG=1 logs warps. The helper only warps the cursor, so
 * nothing persists if the process dies. */
void eom_pointer_lock_start(void);

#endif
