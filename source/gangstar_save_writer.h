#ifndef GANGSTAR_SAVE_WRITER_H
#define GANGSTAR_SAVE_WRITER_H
#include <stdio.h>
#include <sys/stat.h>
/* Write save files in the background (GANGSTAR_SAVE_WRITER).
 *
 * The game saves on its own thread when a mission starts. Collecting the data
 * takes under 3 ms, but opening and closing two files of 4 KB and 1 KB on the
 * memory card took up to 38 ms. A file opened with "w" in the save folder is
 * therefore built in memory; closing it hands the finished contents to a
 * thread that writes the same bytes to the same file, in the same order.
 * The contents are also kept, and read back from memory. Renaming or deleting a
 * save waits until that save is on the card.
 *
 * Around every open the engine also checks the file several times and opens it
 * once with "a+" only to create it. Only this process changes the folder, so
 * what is known about a save answers those without the card. */
void rio_save_writer_root(const char *folder);                // the save folder, ending in '/'
FILE *rio_save_open(const char *path, const char *mode);      // NULL: not a new save file, open it normally
int rio_save_close(FILE *stream, int *result);                // 0: not one of ours
int rio_save_stat(const char *path, struct stat *st, int *result);   // 0: not known, ask the card and note the answer
void rio_save_prime(void);                                    // note every save there is, at startup
void rio_save_note_stat(const char *path, const struct stat *st, int result);
void rio_save_settle(const char *path);                       // before reading it
void rio_save_forget(const char *path);                       // before changing it in any other way
int rio_save_finish(unsigned timeout_ms);                     // before the process ends; 0 if writes are still waiting
unsigned rio_save_failures(void);
#endif
