#ifndef EOM_UNICORN_GUEST_H
#define EOM_UNICORN_GUEST_H
int eom_emulated_guest_is_i386(const char *path);
int eom_emulated_guest_is_i386_root(const char *path,const char *root);
int eom_emulated_guest_run_root(int argc,const char *const *argv,int fex,const char *root);
int eom_emulated_guest_run(int argc, const char *const *argv, int fex);
#endif
