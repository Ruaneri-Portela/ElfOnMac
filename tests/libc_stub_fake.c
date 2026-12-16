/* Link-time symbol provider only. Never shipped with the guest test. */
#define F(name) void name(void) {}
F(__libc_start_main) F(puts) F(printf) F(__vsnprintf_chk) F(malloc) F(free) F(memcpy) F(strlen)
F(strcmp) F(open) F(read) F(write) F(close) F(chdir) F(getcwd) F(__errno_location)
F(elfonmac_unknown_symbol)

F(strndup) F(strcasestr) F(memmem) F(strlcpy) F(strlcat) F(strtok_r) F(reallocarray)
F(isalpha) F(tolower) F(__memcpy_chk) F(pipe) F(dup) F(fcntl) F(gettid) F(getentropy)
