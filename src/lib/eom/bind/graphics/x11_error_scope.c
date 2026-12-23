#include "eom/bind/graphics/x11_error_scope.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

static pthread_once_t once=PTHREAD_ONCE_INIT;
static pthread_mutex_t scope_lock;
static _Atomic(Display *) target;
static _Atomic(XErrorHandler) forward;
static _Atomic int error_code;

static void init(void) {
  pthread_mutexattr_t attr;
  if(pthread_mutexattr_init(&attr)||
     pthread_mutexattr_settype(&attr,PTHREAD_MUTEX_RECURSIVE)||
     pthread_mutex_init(&scope_lock,&attr))abort();
  pthread_mutexattr_destroy(&attr);
}
static int handler(Display *display,XErrorEvent *event) {
  if(display==atomic_load_explicit(&target,memory_order_acquire)) {
    atomic_store_explicit(&error_code,event->error_code,memory_order_release);
    return 0;
  }
  XErrorHandler previous=atomic_load_explicit(&forward,memory_order_acquire);
  return previous&&previous!=handler?previous(display,event):0;
}
void eom_x11_error_begin(eom_x11_error_scope *s,Display *display,
                          const eom_x11_error_api *api) {
  pthread_once(&once,init);
  pthread_mutex_lock(&scope_lock);
  s->api=api?*api:(eom_x11_error_api){XSetErrorHandler,XSync,XLockDisplay,XUnlockDisplay};
  if(!s->api.set_handler||!s->api.sync)abort();
  if(s->api.lock_display&&s->api.unlock_display)s->api.lock_display(display);
  s->display=display;
  s->prior_display=atomic_load_explicit(&target,memory_order_acquire);
  s->prior_forward=atomic_load_explicit(&forward,memory_order_acquire);
  s->prior_error=atomic_exchange_explicit(&error_code,0,memory_order_acq_rel);
  atomic_store_explicit(&target,display,memory_order_release);
  s->previous=s->api.set_handler(handler);
  atomic_store_explicit(&forward,s->previous==handler?s->prior_forward:s->previous,
                        memory_order_release);
}
int eom_x11_error_end(eom_x11_error_scope *s) {
  s->api.sync(s->display,False);
  int error=atomic_load_explicit(&error_code,memory_order_acquire);
  s->api.set_handler(s->previous);
  atomic_store_explicit(&target,s->prior_display,memory_order_release);
  atomic_store_explicit(&forward,s->prior_forward,memory_order_release);
  atomic_store_explicit(&error_code,
    s->prior_error?s->prior_error:(s->prior_display==s->display?error:0),
    memory_order_release);
  if(s->api.lock_display&&s->api.unlock_display)s->api.unlock_display(s->display);
  pthread_mutex_unlock(&scope_lock);
  return error;
}
