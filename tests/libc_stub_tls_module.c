/* TLS-bearing guest shared library for the libc stub: the stub freezes the
 * static TLS layout at the first pthread creation, so loading this after a
 * thread exists must be rejected rather than expose uninitialized TLS. */
__thread int tls_var = 7;
int get_tls(void) { return tls_var; }
