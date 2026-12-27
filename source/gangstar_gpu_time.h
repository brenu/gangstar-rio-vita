#ifndef GANGSTAR_GPU_TIME_H
#define GANGSTAR_GPU_TIME_H
// Logs the chip's time per frame since the last call, by the size of what was drawn into.
void gangstar_gpu_time_report(const char *name, unsigned frames);
#endif
