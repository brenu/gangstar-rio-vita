#include "gangstar_save_writer.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static char dir[64], path[128], other[128];
static void save(const char *file, const char *text, size_t n) {
    FILE *f = rio_save_open(file, "wb"); assert(f);
    struct stat st; int known = 9;
    assert(rio_save_stat(file, &st, &known) && !known && !st.st_size && S_ISREG(st.st_mode));   // truncated, as on the card
    assert(!setvbuf(f, NULL, _IOFBF, 65536));
    for (size_t i = 0; i < n; i += 7) assert(fwrite(text + i, 1, n - i < 7 ? n - i : 7, f) == (n - i < 7 ? n - i : 7));
    int result = 9; assert(rio_save_close(f, &result) && !result);
    assert(rio_save_stat(file, &st, &known) && !known && (size_t)st.st_size == n);   // without waiting
}
static void check(const char *file, const char *text, size_t n) {
    rio_save_settle(file);
    FILE *f = fopen(file, "rb"); assert(f);
    char *got = malloc(n + 1); assert(fread(got, 1, n + 1, f) == n && !memcmp(got, text, n)); free(got); fclose(f);
}
int main(void) {
    strcpy(dir, "/tmp/gangstar-saves-XXXXXX"); assert(mkdtemp(dir)); strcat(dir, "/");
    char text[5000]; for (size_t i = 0; i < sizeof(text); ++i) text[i] = (char)(i * 31 + i / 256);
    snprintf(path, sizeof(path), "%sGangstar3.sav", dir); snprintf(other, sizeof(other), "%sMissions.sav", dir);
    assert(!rio_save_open(path, "wb"));                      // no folder known yet
    rio_save_writer_root(dir);
    assert(!rio_save_open(path, "rb") && !rio_save_open(path, "r+b") && !rio_save_open(path, "ab") && !rio_save_open(path, "w+b"));
    char outside[160]; snprintf(outside, sizeof(outside), "%ssub/x", dir); assert(!rio_save_open(outside, "wb") && !rio_save_open("/tmp/x", "wb") && !rio_save_open(dir, "wb"));
    struct stat st; int known = 9;
    assert(!rio_save_open(path, "a+b") && !rio_save_stat(path, &st, &known));   // nothing known yet
    errno = 0; int missing = stat(path, &st); rio_save_note_stat(path, &st, missing);
    assert(rio_save_stat(path, &st, &known) && known == -1 && errno == ENOENT && !rio_save_open(path, "a+b"));
    save(path, text, 4184); save(other, text + 5, 1316);
    check(path, text, 4184); check(other, text + 5, 1316);
    save(path, "", 0); check(path, "", 0);                    // truncated like fopen("w") + fclose
    // The engine's "create it if missing" on a file that exists leaves it alone; written to, it appends.
    { FILE *a = rio_save_open(other, "a+b"); int res = 9; assert(a && rio_save_close(a, &res) && !res); check(other, text + 5, 1316); }
    { FILE *a = rio_save_open(other, "a+b"); int res = 9; assert(a && fwrite(text + 5 + 1316, 1, 20, a) == 20 && rio_save_close(a, &res) && !res); check(other, text + 5, 1336); }
    // Changed or deleted in another way: asked again.
    rio_save_forget(other); assert(!rio_save_stat(other, &st, &known)); assert(!stat(other, &st)); rio_save_note_stat(other, &st, 0);
    assert(rio_save_stat(other, &st, &known) && !known && st.st_size == 1336);
    rio_save_forget(other); rio_save_forget(path); rio_save_prime();   // as at startup
    assert(rio_save_stat(other, &st, &known) && !known && st.st_size == 1336);
    // Read back while it may still be waiting: exactly the new contents, seekable, and nothing after the end.
    for (unsigned round = 0; round < 60; ++round) {
        const size_t n = 1 + round * 83 % 4900; save(path, text + round, n);
        FILE *f = rio_save_open(path, "rb"); if (!f) { rio_save_settle(path); f = fopen(path, "rb"); }
        char back[5000]; assert(f && fread(back, 1, sizeof(back), f) == n && !memcmp(back, text + round, n) && feof(f));
        assert(!fseek(f, 0, SEEK_END) && (size_t)ftell(f) == n && !fseek(f, (long)(n / 2), SEEK_SET) && fgetc(f) == (unsigned char)text[round + n / 2]);
        int res; assert(!rio_save_close(f, &res)); fclose(f);
    }
    // Read back when nothing is waiting any more, and after a restart: still without the card.
    save(path, text + 3, 4184); rio_save_settle(path);
    for (unsigned round = 0; round < 3; ++round) {
        char moved[160], back[5000]; snprintf(moved, sizeof(moved), "%s-away", path);
        assert(!rename(path, moved));   // behind its back: proves the file is not opened
        FILE *f = rio_save_open(path, "rb"); assert(f && fread(back, 1, sizeof(back), f) == 4184 && !memcmp(back, text + 3, 4184)); fclose(f);
        assert(!rename(moved, path));
        rio_save_forget(path); assert(!rio_save_open(path, "rb"));   // changed another way: from the card again
        rio_save_prime();
    }
    // Many quick saves: the last contents win, for both files, and nothing is lost when the queue fills.
    for (unsigned i = 0; i < 400; ++i) { save(path, text + i, 4000 + i); save(i % 3 ? other : path, text + i + 1, 900 + i); }
    save(path, text + 9, 77); save(other, text + 11, 78);
    assert(rio_save_finish(5000)); check(path, text + 9, 77); check(other, text + 11, 78);
    // Other files pass through, and a stream that is not ours is left to its owner.
    FILE *f = tmpfile(); int result; assert(!rio_save_close(f, &result)); fclose(f);
    assert(!rio_save_failures());
    assert(rio_save_stat(path, &st, &known) && st.st_size == 77);
    if (geteuid()) {   // a card that refuses the write: retried, then counted, and the next save still works
        assert(!chmod(path, 0444)); save(path, text, 10); rio_save_settle(path); assert(rio_save_failures() == 1);
        assert(!rio_save_stat(path, &st, &known)); check(path, text + 9, 77);   // the size is no longer taken for granted
        assert(!chmod(path, 0444)); save(path, text, 20); usleep(100000); assert(!chmod(path, 0644));   // recovers while retrying
        check(path, text, 20); assert(rio_save_failures() == 1);
    }
    remove(path); remove(other); dir[strlen(dir) - 1] = 0; rmdir(dir);
    puts("Save writer: exact contents and order, reads wait, truncation, quick repeats, full queue, pass-through, failure and retry passed");
    return 0;
}
