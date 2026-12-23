#include "src/lib/bind/graphics/x11_error_scope.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static XErrorHandler current;
static int forwarded;
static Display *a=(Display *)(uintptr_t)1,*b=(Display *)(uintptr_t)2;
static int original(Display *d,XErrorEvent *ev) {
  (void)d;(void)ev;forwarded++;return 0;
}
static XErrorHandler set(XErrorHandler h) {
  XErrorHandler old=current;current=h;return old;
}
static int sync_display(Display *d,Bool discard) {
  (void)d;(void)discard;return 0;
}
int main(void) {
  current=original;
  eom_x11_error_api api={set,sync_display,0,0};
  eom_x11_error_scope outer,inner;
  XErrorEvent event={.error_code=3};
  eom_x11_error_begin(&outer,a,&api);
  current(b,&event);assert(forwarded==1);
  eom_x11_error_begin(&inner,a,&api);
  current(a,&event);
  assert(eom_x11_error_end(&inner)==3);
  assert(eom_x11_error_end(&outer)==3);
  assert(current==original);
  eom_x11_error_begin(&outer,b,&api);
  current(a,&event);assert(forwarded==2);
  assert(eom_x11_error_end(&outer)==0&&current==original);
  puts("nested X11 error scopes preserve and restore previous handlers");
}
