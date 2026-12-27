#include "gangstar_save_writer.h"
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __vita__
#include "utils/logger.h"
#include <psp2/kernel/threadmgr.h>
#else
#define l_error(...) ((void)0)
#define l_warn(...) ((void)0)
#endif

#define QUEUE 8u
#define STREAMS 4u
#define KNOWN 8u
#define PATH 192u
#define ATTEMPTS 4u
#define KEEP 65536u              // contents up to this size are kept for reading back

typedef struct { char path[PATH]; char *data; size_t size; } Save;
static struct { FILE *stream; int append; Save save; } open_saves[STREAMS];
// state: 0 unused, 1 exists, 2 missing. data: what the file holds (st_size bytes), NULL if not kept.
static struct { char path[PATH]; int state; struct stat st; char *data; } known[KNOWN];
static Save queue[QUEUE];
static unsigned queue_head, queued;     // the head stays queued until it is on the card
static int writing;
static atomic_uint busy, building, failures;   // queued saves and open streams, readable without the lock
static int worker_state;                // 0 not started, 1 running, -1 could not start
static char root[PATH]; static size_t root_length;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

void rio_save_writer_root(const char *folder) {
    root_length = strlen(folder);
    if (root_length + 1 > sizeof(root)) { root_length = 0; return; }
    memcpy(root, folder, root_length + 1);
}
static void drop_known(unsigned i) { known[i].state = 0; free(known[i].data); known[i].data = NULL; }
// With the lock held: keep a copy of what the file now holds, so reading it back never needs the card.
static void keep_contents(int i, const char *data, size_t size) {
    free(known[i].data);
    known[i].data = size && size <= KEEP ? malloc(size) : NULL;
    if (known[i].data) memcpy(known[i].data, data, size);
}
static int find_known(const char *path, int make);
static void prime_contents(const char *path, size_t size) {   // at startup, before the game runs
    char *data = size && size <= KEEP ? malloc(size) : NULL;
    FILE *f = data ? fopen(path, "rb") : NULL;
    if (f && fread(data, 1, size, f) == size) {
        pthread_mutex_lock(&mutex);
        int i = find_known(path, 0);
        if (i >= 0 && known[i].state == 1 && (size_t)known[i].st.st_size == size) keep_contents(i, data, size);
        pthread_mutex_unlock(&mutex);
    }
    if (f) fclose(f);
    free(data);
}
void rio_save_prime(void) {
    DIR *d = root_length ? opendir(root) : NULL;
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)); ) {
        char path[PATH]; struct stat st;
        if (e->d_name[0] == '.' || root_length + strlen(e->d_name) >= sizeof(path)) continue;
        strcpy(path, root); strcat(path, e->d_name);
        if (!stat(path, &st) && S_ISREG(st.st_mode)) { rio_save_note_stat(path, &st, 0); prime_contents(path, (size_t)st.st_size); }
    }
    closedir(d);
}
static int is_save(const char *path) {
    if (!root_length || !path) return 0;
    size_t length = strlen(path);
    return length > root_length && length < PATH && !strncmp(path, root, root_length) && !strchr(path + root_length, '/');
}
// With the lock held. An entry is made only when asked to and when there is room.
static int find_known(const char *path, int make) {
    int empty = -1;
    for (unsigned i = 0; i < KNOWN; ++i) {
        if (!known[i].state) { if (empty < 0) empty = (int)i; }
        else if (!strcmp(known[i].path, path)) return (int)i;
    }
    if (!make || empty < 0) return -1;
    strcpy(known[empty].path, path); memset(&known[empty].st, 0, sizeof(known[empty].st));
    return empty;
}
static void know_contents(const char *path, const char *data, size_t size) {
    int i = find_known(path, 1);
    if (i < 0) return;
    if (known[i].state != 1) {
        memset(&known[i].st, 0, sizeof(known[i].st));
        known[i].st.st_mode = S_IFREG | 0666; known[i].st.st_nlink = 1; known[i].st.st_blksize = 4096;
    }
    keep_contents(i, data, size);
    known[i].state = 1; known[i].st.st_size = (off_t)size; known[i].st.st_mtime = time(NULL);
}
static void pause_ms(unsigned ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&t, NULL); }

static int write_once(const Save *s) {
    FILE *f = fopen(s->path, "wb");
    if (!f) return 0;
    int ok = !s->size || fwrite(s->data, 1, s->size, f) == s->size;
    return !fclose(f) && ok;
}
static int write_save(const Save *s) {
    for (unsigned attempt = 0; attempt < ATTEMPTS; ++attempt) {
        if (attempt) pause_ms(100u << attempt);
        if (write_once(s)) return 1;
    }
    atomic_fetch_add(&failures, 1);
    l_error("Gangstar: could not write save %s (%u bytes)", s->path, (unsigned)s->size);
    return 0;
}
static void *worker(void *unused) {
    (void)unused;
#ifdef __vita__
    sceKernelChangeThreadPriority(0, 191);
#endif
    pthread_mutex_lock(&mutex);
    for (;;) {
        while (!queued) pthread_cond_wait(&changed, &mutex);
        Save *s = &queue[queue_head];
        writing = 1;                    // from here its contents may no longer be replaced
        pthread_mutex_unlock(&mutex);
        const int ok = write_save(s);
        pthread_mutex_lock(&mutex);
        if (!ok) { int i = find_known(s->path, 0); if (i >= 0) drop_known((unsigned)i); }
        free(s->data); s->data = NULL;
        writing = 0; queue_head = (queue_head + 1) % QUEUE; --queued;
        atomic_fetch_sub(&busy, 1);
        pthread_cond_broadcast(&changed);
    }
    return NULL;
}
static int start_worker(void) {   // with the lock held
    if (!worker_state) {
        pthread_t thread;
        worker_state = pthread_create(&thread, NULL, worker, NULL) ? -1 : 1;
        if (worker_state > 0) pthread_detach(thread);
        else l_warn("Gangstar: no save thread; saves are written by the game thread");
    }
    return worker_state > 0;
}

// A save read back from memory: the card can take 200 ms to open a file while it is busy.
// What is known is always the newest save, whether or not it is on the card yet.
static FILE *read_kept(const char *path) {
    FILE *stream = NULL;
    pthread_mutex_lock(&mutex);
    const int i = find_known(path, 0);
    if (i >= 0 && known[i].state == 1 && known[i].data) {
        const size_t size = (size_t)known[i].st.st_size;
        stream = fmemopen(NULL, size + 1, "w+b");   // owns its copy; the extra byte is the terminator
        if (stream && (fwrite(known[i].data, 1, size, stream) != size || fflush(stream) || fseek(stream, 0, SEEK_SET))) { fclose(stream); stream = NULL; }
    }
    pthread_mutex_unlock(&mutex);
    return stream;
}
FILE *rio_save_open(const char *path, const char *mode) {
    if (mode[0] == 'r' && !strchr(mode, '+')) return is_save(path) ? read_kept(path) : NULL;
    const int append = mode[0] == 'a' && strchr(mode, '+');
    if (!is_save(path) || (!append && (mode[0] != 'w' || strchr(mode, '+')))) return NULL;
    if (append) {   // the engine's "create it if missing": nothing to do for a file that is there
        pthread_mutex_lock(&mutex);
        int i = find_known(path, 0), exists = i >= 0 && known[i].state == 1;
        pthread_mutex_unlock(&mutex);
        if (!exists) return NULL;
    }
    FILE *stream = NULL;
    pthread_mutex_lock(&mutex);
    for (unsigned i = 0; i < STREAMS; ++i) {
        if (open_saves[i].stream) continue;
        Save *s = &open_saves[i].save;
        s->data = NULL; s->size = 0; strcpy(s->path, path); open_saves[i].append = append;
        stream = open_saves[i].stream = open_memstream(&s->data, &s->size);
        if (stream) atomic_fetch_add(&building, 1);
        break;
    }
    pthread_mutex_unlock(&mutex);
    return stream;
}

int rio_save_close(FILE *stream, int *result) {
    if (!atomic_load(&building)) return 0;
    pthread_mutex_lock(&mutex);
    unsigned i = 0;
    while (i < STREAMS && open_saves[i].stream != stream) ++i;
    if (i == STREAMS || !stream) { pthread_mutex_unlock(&mutex); return 0; }
    int bad = ferror(stream);
    bad |= fclose(stream);              // sets the contents and their size
    Save s = open_saves[i].save;
    open_saves[i].stream = NULL; atomic_fetch_sub(&building, 1);
    if (bad || (!s.data && s.size)) {   // out of memory: the file on the card stays as it was
        free(s.data); pthread_mutex_unlock(&mutex);
        atomic_fetch_add(&failures, 1); l_error("Gangstar: could not build save %s", s.path);
        errno = ENOMEM; *result = EOF; return 1;
    }
    *result = 0;
    if (open_saves[i].append) {   // written to after all: add it to the file itself
        pthread_mutex_unlock(&mutex);
        if (s.size) {
            rio_save_forget(s.path);
            FILE *f = fopen(s.path, "ab");
            if (!f || fwrite(s.data, 1, s.size, f) != s.size) *result = EOF;
            if (f && fclose(f)) *result = EOF;
        }
        free(s.data); return 1;
    }
    know_contents(s.path, s.data, s.size);
    if (!start_worker()) {
        pthread_mutex_unlock(&mutex);
        if (!write_save(&s)) { rio_save_forget(s.path); *result = EOF; }
        free(s.data); return 1;
    }
    // The newest waiting save of the same file replaces it: the whole file is rewritten anyway.
    if (queued > (writing ? 1u : 0u)) {
        Save *last = &queue[(queue_head + queued - 1) % QUEUE];
        if (!strcmp(last->path, s.path)) { free(last->data); *last = s; pthread_mutex_unlock(&mutex); return 1; }
    }
    while (queued == QUEUE) pthread_cond_wait(&changed, &mutex);
    queue[(queue_head + queued++) % QUEUE] = s;
    atomic_fetch_add(&busy, 1);
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&mutex);
    return 1;
}

int rio_save_stat(const char *path, struct stat *st, int *result) {
    if (!is_save(path)) return 0;
    int answered = 0;
    pthread_mutex_lock(&mutex);
    int i = find_known(path, 0);
    if (i >= 0 && known[i].state == 1) {
        *st = known[i].st; *result = 0; answered = 1;
        // Open for writing right now: truncated, nothing written yet.
        for (unsigned k = 0; k < STREAMS; ++k)
            if (open_saves[k].stream && !open_saves[k].append && !strcmp(open_saves[k].save.path, path)) st->st_size = 0;
    } else if (i >= 0) {
        for (unsigned k = 0; k < STREAMS; ++k)
            if (open_saves[k].stream && !strcmp(open_saves[k].save.path, path)) {
                memset(st, 0, sizeof(*st)); st->st_mode = S_IFREG | 0666; st->st_nlink = 1; *result = 0; answered = 1;
            }
        if (!answered) { errno = ENOENT; *result = -1; answered = 1; }
    } else for (unsigned k = 0; k < STREAMS && !answered; ++k)
        if (open_saves[k].stream && !open_saves[k].append && !strcmp(open_saves[k].save.path, path)) {
            memset(st, 0, sizeof(*st)); st->st_mode = S_IFREG | 0666; st->st_nlink = 1; *result = 0; answered = 1;
        }
    pthread_mutex_unlock(&mutex);
    return answered;
}
void rio_save_note_stat(const char *path, const struct stat *st, int result) {
    if (!is_save(path) || (result && errno != ENOENT)) return;
    int saved = errno;
    pthread_mutex_lock(&mutex);
    // A save handed over meanwhile already said what the file will be.
    if (find_known(path, 0) < 0) {
        int i = find_known(path, 1);
        if (i >= 0) { known[i].state = result ? 2 : 1; if (!result) known[i].st = *st; }
    }
    pthread_mutex_unlock(&mutex);
    errno = saved;
}
void rio_save_settle(const char *path) {
    // Any other spelling of a path into the folder contains its name: then wait for all of them.
    if (!atomic_load(&busy) || !path || !strstr(path, "saves")) return;
    const int one = is_save(path);
    int saved = errno;
    pthread_mutex_lock(&mutex);
    for (;;) {
        unsigned waiting = 0;
        for (unsigned i = 0; i < queued; ++i) waiting += !one || !strcmp(queue[(queue_head + i) % QUEUE].path, path);
        if (!waiting) break;
        pthread_cond_wait(&changed, &mutex);
    }
    pthread_mutex_unlock(&mutex);
    errno = saved;
}
void rio_save_forget(const char *path) {
    if (!path || !strstr(path, "saves")) return;
    rio_save_settle(path);
    const int one = is_save(path);
    pthread_mutex_lock(&mutex);
    for (unsigned i = 0; i < KNOWN; ++i) if (!one || !strcmp(known[i].path, path)) drop_known(i);
    pthread_mutex_unlock(&mutex);
}
int rio_save_finish(unsigned timeout_ms) {
    for (unsigned waited = 0; atomic_load(&busy); waited += 5) { if (waited >= timeout_ms) return 0; pause_ms(5); }
    return 1;
}
unsigned rio_save_failures(void) { return atomic_load(&failures); }
