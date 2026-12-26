#ifndef GANGSTAR_FORK_H
#define GANGSTAR_FORK_H
/* Splits one step of the frame across cores and waits for it to finish.
 * Pieces must not depend on each other. A call made while another one is
 * running (another thread, or from inside a piece) runs on its own thread. */
typedef void (*GangstarForkPiece)(const void *context, unsigned piece);
int gangstar_fork_start(void);   // starts the helper threads; 0 if none (run() still works)
void gangstar_fork_run(GangstarForkPiece fn, const void *context, unsigned pieces);
void gangstar_fork_counts(unsigned *by_caller, unsigned *by_helpers);   // since the last call
#endif
