/* Link-time symbol provider only. Never shipped with the guest test. */
#define F(name) void name(void) {}
F(__libc_start_main) F(puts) F(printf) F(malloc) F(free) F(memcpy) F(strlen)
F(strcmp) F(open) F(read) F(write) F(close) F(chdir) F(getcwd) F(__errno_location)
F(elfonmac_unknown_symbol)
